/* P5b: 3-stage inference pipeline for the RK3588 (OpenHarmony) perf project.
 *
 *   reader/letterbox -> [queue] -> NPU inference -> [queue] -> POST
 *
 * Bounded queues with backpressure. Reports per-stage throughput/latency and
 * end-to-end FPS: pipelined e2e ~= 1/max(stage), serial was 1/sum(stage).
 *
 * Usage: bench_pipe <model.rknn> <image.jpg> <frames> [queue_depth]
 * SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "stb_image.h"

#include "rknn_api.h"

#define IMG_SIZE 640
#define NUM_CLASSES 80
#define OBJ_THRESH 0.25f
#define NMS_THRESH 0.45f
#define MAX_SLOTS 8

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

/* ---------------- postprocess (quantized-domain, from bench_staged) ---------------- */
typedef struct { float x1, y1, x2, y2, score; int cls; } Det;

static void softmax16(const float* in, float* out) {
    float m = in[0];
    for (int i = 1; i < 16; i++) if (in[i] > m) m = in[i];
    float s = 0;
    for (int i = 0; i < 16; i++) { out[i] = expf(in[i] - m); s += out[i]; }
    for (int i = 0; i < 16; i++) out[i] /= s;
}

static void nms(Det* dets, int n, int* keep, int* n_keep) {
    int order[512], used[512];
    *n_keep = 0;
    for (int i = 0; i < n; i++) { order[i] = i; used[i] = 0; }
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (dets[order[j]].score > dets[order[i]].score) {
                int t = order[i]; order[i] = order[j]; order[j] = t;
            }
    for (int i = 0; i < n; i++) {
        int a = order[i];
        if (used[a]) continue;
        keep[(*n_keep)++] = a;
        for (int j = i + 1; j < n; j++) {
            int b = order[j];
            if (used[b] || dets[a].cls != dets[b].cls) continue;
            float xx1 = dets[a].x1 > dets[b].x1 ? dets[a].x1 : dets[b].x1;
            float yy1 = dets[a].y1 > dets[b].y1 ? dets[a].y1 : dets[b].y1;
            float xx2 = dets[a].x2 < dets[b].x2 ? dets[a].x2 : dets[b].x2;
            float yy2 = dets[a].y2 < dets[b].y2 ? dets[a].y2 : dets[b].y2;
            float w = xx2 - xx1 + 0.00001f, h = yy2 - yy1 + 0.00001f;
            if (w <= 0 || h <= 0) continue;
            float inter = w * h;
            float area_a = (dets[a].x2 - dets[a].x1) * (dets[a].y2 - dets[a].y1);
            float area_b = (dets[b].x2 - dets[b].x1) * (dets[b].y2 - dets[b].y1);
            float ovr = inter / (area_a + area_b - inter);
            if (ovr > NMS_THRESH) used[b] = 1;
        }
    }
}

static rknn_tensor_attr g_out_attr[32];
static int g_n_out;
static size_t g_i8sz[32];

static int detect_post_quant(int8_t** outs, Det* dets, int max_dets) {
    int n_det = 0;
    int pair = g_n_out / 3;
    for (int b = 0; b < 3; b++) {
        const int8_t* box_t = outs[b * pair];
        const int8_t* cls_t = outs[b * pair + 1];
        const rknn_tensor_attr* ba = &g_out_attr[b * pair];
        const rknn_tensor_attr* ca = &g_out_attr[b * pair + 1];
        int grid_h = ba->dims[2], grid_w = ba->dims[3];
        int stride_h = IMG_SIZE / grid_h, stride_w = IMG_SIZE / grid_w;
        const float bs = ba->scale, bz = (float)ba->zp;
        const float cs = ca->scale, cz = (float)ca->zp;
        int i8_thresh = (int)ceilf(OBJ_THRESH / cs + cz);
        for (int y = 0; y < grid_h; y++) {
            for (int x = 0; x < grid_w; x++) {
                int best_i8 = -128; int bc = -1;
                const int8_t* col = cls_t + y * grid_w + x;
                for (int c = 0; c < NUM_CLASSES; c++) {
                    int v = col[c * grid_h * grid_w];
                    if (v > best_i8) { best_i8 = v; bc = c; }
                }
                if (best_i8 < i8_thresh) continue;
                float d[4];
                for (int g = 0; g < 4; g++) {
                    float sm[16];
                    for (int bin = 0; bin < 16; bin++)
                        sm[bin] = ((float)box_t[((g * 16 + bin) * grid_h + y) * grid_w + x] - bz) * bs;
                    softmax16(sm, sm);
                    float acc = 0;
                    for (int i = 0; i < 16; i++) acc += sm[i] * i;
                    d[g] = acc;
                }
                if (n_det < max_dets) {
                    dets[n_det].x1 = (x + 0.5f - d[0]) * stride_w;
                    dets[n_det].y1 = (y + 0.5f - d[1]) * stride_h;
                    dets[n_det].x2 = (x + 0.5f + d[2]) * stride_w;
                    dets[n_det].y2 = (x + 0.5f + d[3]) * stride_h;
                    dets[n_det].score = ((float)best_i8 - cz) * cs;
                    dets[n_det].cls = bc;
                    n_det++;
                }
            }
        }
    }
    int keep[512], n_keep = 0;
    Det tmp[512];
    nms(dets, n_det, keep, &n_keep);
    for (int i = 0; i < n_keep; i++) tmp[i] = dets[keep[i]];
    memcpy(dets, tmp, sizeof(Det) * n_keep);
    return n_keep;
}

/* ---------------- letterbox ---------------- */
static void letterbox(unsigned char* src, int sw, int sh, unsigned char* dst) {
    float scale = (float)IMG_SIZE / (sw > sh ? sw : sh);
    int nw = (int)(sw * scale), nh = (int)(sh * scale);
    int pad_x = (IMG_SIZE - nw) / 2, pad_y = (IMG_SIZE - nh) / 2;
    memset(dst, 0, (size_t)IMG_SIZE * IMG_SIZE * 3);
    for (int y = 0; y < nh; y++) {
        int sy = (int)(y / scale); if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < nw; x++) {
            int sx = (int)(x / scale); if (sx >= sw) sx = sw - 1;
            memcpy(dst + ((y + pad_y) * IMG_SIZE + x + pad_x) * 3,
                   src + (sy * sw + sx) * 3, 3);
        }
    }
}

/* ---------------- pipeline slots ---------------- */
typedef struct {
    unsigned char* lb;      /* letterboxed RGB frame   */
    int8_t*        out[32]; /* raw int8 outputs        */
    int            frame_idx;
    int            dets;
    double         pre_ms, inf_ms, post_ms;
} slot_t;

/* slot pools: pre-allocated per slot id so no malloc in steady state */
static slot_t slots_all[MAX_SLOTS];
static int q_free[MAX_SLOTS];
static pthread_mutex_t g_free_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_free_cond = PTHREAD_COND_INITIALIZER;

static void slot_pool_init(int depth, size_t lb_sz) {
    for (int i = 0; i < depth; i++) {
        slots_all[i].lb = (unsigned char*)malloc(lb_sz);
        for (int o = 0; o < g_n_out; o++)
            slots_all[i].out[o] = (int8_t*)malloc(g_i8sz[o]);
        q_free[i] = 1;
    }
}

static void slot_release(int id) {
    pthread_mutex_lock(&g_free_mu);
    q_free[id] = 1;
    pthread_cond_signal(&g_free_cond);
    pthread_mutex_unlock(&g_free_mu);
}

/* generic stage queue over slot ids */
typedef struct {
    int ids[MAX_SLOTS];
    int head, tail, count, cap;
    int closed;
    pthread_mutex_t mu;
    pthread_cond_t not_full, not_empty;
} squeue_t;

static void sq_init(squeue_t* q, int cap) {
    q->head = q->tail = q->count = 0;
    q->cap = cap;
    q->closed = 0;
    pthread_mutex_init(&q->mu, NULL);
    pthread_cond_init(&q->not_full, NULL);
    pthread_cond_init(&q->not_empty, NULL);
}

static void sq_push(squeue_t* q, int id) {
    pthread_mutex_lock(&q->mu);
    while (q->count == q->cap && !q->closed) pthread_cond_wait(&q->not_full, &q->mu);
    q->ids[q->tail] = id;
    q->tail = (q->tail + 1) % q->cap;
    q->count++;
    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->mu);
}

static int sq_pop(squeue_t* q) {
    pthread_mutex_lock(&q->mu);
    while (q->count == 0 && !q->closed) pthread_cond_wait(&q->not_empty, &q->mu);
    if (q->count == 0 && q->closed) { pthread_mutex_unlock(&q->mu); return -1; }
    int id = q->ids[q->head];
    q->head = (q->head + 1) % q->cap;
    q->count--;
    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->mu);
    return id;
}

static squeue_t sq_a, sq_b; /* pre->inf, inf->post */

/* ---------------- stages ---------------- */
typedef struct {
    unsigned char* src;
    int sw, sh;
    int frames;
} prod_arg_t;

static double g_pre_ms, g_inf_ms, g_post_ms;
static int g_frame_count;

static void* prod_thread(void* arg) {
    prod_arg_t* a = (prod_arg_t*)arg;
    for (int f = 0; f < a->frames; f++) {
        int id = -1;
        pthread_mutex_lock(&g_free_mu);
        while (id < 0) {
            for (int i = 0; i < MAX_SLOTS; i++)
                if (q_free[i]) { q_free[i] = 0; id = i; break; }
            if (id < 0) pthread_cond_wait(&g_free_cond, &g_free_mu);
        }
        pthread_mutex_unlock(&g_free_mu);

        double t0 = now_ms();
        letterbox(a->src, a->sw, a->sh, slots_all[id].lb);
        slots_all[id].pre_ms = now_ms() - t0;
        slots_all[id].frame_idx = f;
        sq_push(&sq_a, id);
    }
    pthread_mutex_lock(&sq_a.mu);
    sq_a.closed = 1;
    pthread_cond_broadcast(&sq_a.not_empty);
    pthread_mutex_unlock(&sq_a.mu);
    return NULL;
}

typedef struct { rknn_context ctx; } inf_arg_t;

static void* inf_thread(void* arg) {
    inf_arg_t* a = (inf_arg_t*)arg;
    for (;;) {
        int id = sq_pop(&sq_a);
        if (id < 0) break;
        double t0 = now_ms();

        rknn_input inputs[1];
        memset(inputs, 0, sizeof(inputs));
        inputs[0].index = 0;
        inputs[0].type = RKNN_TENSOR_UINT8;
        inputs[0].fmt = RKNN_TENSOR_NHWC;
        inputs[0].buf = slots_all[id].lb;
        inputs[0].size = (uint32_t)(IMG_SIZE * IMG_SIZE * 3);
        if (rknn_inputs_set(a->ctx, 1, inputs) != RKNN_SUCC) { fprintf(stderr, "inputs_set failed\n"); break; }
        if (rknn_run(a->ctx, NULL) != RKNN_SUCC) { fprintf(stderr, "run failed\n"); break; }

        rknn_output outputs[32];
        memset(outputs, 0, sizeof(outputs));
        for (int i = 0; i < g_n_out; i++) {
            outputs[i].want_float = 0;
            outputs[i].is_prealloc = 1;
            outputs[i].index = i;
            outputs[i].buf = slots_all[id].out[i];
            outputs[i].size = (uint32_t)g_i8sz[i];
        }
        if (rknn_outputs_get(a->ctx, g_n_out, outputs, NULL) != RKNN_SUCC) { fprintf(stderr, "outputs_get failed\n"); break; }
        slots_all[id].inf_ms = now_ms() - t0;
        sq_push(&sq_b, id);
    }
    pthread_mutex_lock(&sq_b.mu);
    sq_b.closed = 1;
    pthread_cond_broadcast(&sq_b.not_empty);
    pthread_mutex_unlock(&sq_b.mu);
    return NULL;
}

static void* post_thread(void* arg) {
    (void)arg;
    int last_dets = 0;
    for (;;) {
        int id = sq_pop(&sq_b);
        if (id < 0) break;
        double t0 = now_ms();
        Det dets[512];
        int nd = detect_post_quant(slots_all[id].out, dets, 512);
        slots_all[id].dets = nd;
        last_dets = nd;
        slots_all[id].post_ms = now_ms() - t0;
        g_pre_ms += slots_all[id].pre_ms;
        g_inf_ms += slots_all[id].inf_ms;
        g_post_ms += slots_all[id].post_ms;
        g_frame_count++;
        slot_release(id);
    }
    printf("post: last dets=%d\n", last_dets);
    return NULL;
}

/* ---------------- main ---------------- */
int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <model.rknn> <image.jpg> <frames> [queue_depth=%d]\n", argv[0], MAX_SLOTS);
        return 2;
    }
    const char* model_path = argv[1];
    const char* img_path = argv[2];
    int frames = atoi(argv[3]);
    int depth = (argc > 4) ? atoi(argv[4]) : 3;
    if (depth < 2) depth = 2;
    if (depth > MAX_SLOTS) depth = MAX_SLOTS;

    rknn_context ctx = 0;
    if (rknn_init(&ctx, (void*)model_path, 0, 0, NULL) < 0) { fprintf(stderr, "rknn_init failed\n"); return 1; }
    rknn_input_output_num io_num;
    rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    g_n_out = io_num.n_output;
    for (int i = 0; i < g_n_out; i++) {
        memset(&g_out_attr[i], 0, sizeof(g_out_attr[i]));
        g_out_attr[i].index = i;
        rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &g_out_attr[i], sizeof(g_out_attr[i]));
        g_i8sz[i] = g_out_attr[i].size;
    }
    printf("model: %d inputs, %d outputs | queue depth %d\n", io_num.n_input, g_n_out, depth);

    int sw, sh, ch;
    unsigned char* src = stbi_load(img_path, &sw, &sh, &ch, 3);
    if (!src) { fprintf(stderr, "load %s failed\n", img_path); return 1; }

    slot_pool_init(depth, (size_t)IMG_SIZE * IMG_SIZE * 3);
    sq_init(&sq_a, depth);
    sq_init(&sq_b, depth);

    /* warm up one inference so runtime init noise stays out of the timing */
    {
        unsigned char* lb = (unsigned char*)malloc((size_t)IMG_SIZE * IMG_SIZE * 3);
        letterbox(src, sw, sh, lb);
        rknn_input inputs[1];
        memset(inputs, 0, sizeof(inputs));
        inputs[0].index = 0;
        inputs[0].type = RKNN_TENSOR_UINT8;
        inputs[0].fmt = RKNN_TENSOR_NHWC;
        inputs[0].buf = lb;
        inputs[0].size = (uint32_t)(IMG_SIZE * IMG_SIZE * 3);
        rknn_inputs_set(ctx, 1, inputs);
        rknn_run(ctx, NULL);
        rknn_output outputs[32];
        memset(outputs, 0, sizeof(outputs));
        for (int i = 0; i < g_n_out; i++) { outputs[i].want_float = 0; outputs[i].index = i; }
        rknn_outputs_get(ctx, g_n_out, outputs, NULL);
        for (int i = 0; i < g_n_out; i++) free(outputs[i].buf);
        free(lb);
    }

    pthread_t t_prod, t_inf, t_post;
    prod_arg_t pa = { src, sw, sh, frames };
    inf_arg_t ia = { ctx };
    double wall0 = now_ms();
    pthread_create(&t_post, NULL, post_thread, NULL);
    pthread_create(&t_inf, NULL, inf_thread, &ia);
    pthread_create(&t_prod, NULL, prod_thread, &pa);
    pthread_join(t_prod, NULL);
    pthread_join(t_inf, NULL);
    pthread_join(t_post, NULL);
    double wall_ms = now_ms() - wall0;

    if (g_frame_count > 0) {
        double pre_a = g_pre_ms / g_frame_count;
        double inf_a = g_inf_ms / g_frame_count;
        double post_a = g_post_ms / g_frame_count;
        double bottleneck = inf_a > pre_a ? inf_a : pre_a;
        if (post_a > bottleneck) bottleneck = post_a;
        double serial_ms = pre_a + inf_a + post_a;
        printf("\n=== pipeline (%d frames, depth %d, %.1f s wall) ===\n", g_frame_count, depth, wall_ms / 1e3);
        printf("e2e pipelined : %8.1f FPS (%.2f ms/frame wall)\n", g_frame_count * 1000.0 / wall_ms, wall_ms / g_frame_count);
        printf("stage avg     : PRE %.2f | INF(set+run+get) %.2f | POST %.2f ms\n", pre_a, inf_a, post_a);
        printf("bottleneck    : %.2f ms/stage -> theoretical steady-state %.1f FPS\n", bottleneck, 1000.0 / bottleneck);
        printf("serial baseline: sum=%.2f ms -> %.1f FPS | pipelined speedup %.2fx\n",
               serial_ms, 1000.0 / serial_ms, serial_ms / (wall_ms / g_frame_count));
    }

    rknn_destroy(ctx);
    free(src);
    return 0;
}
