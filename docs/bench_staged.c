/*
 * bench_staged: staged-timing benchmark for the RK3588 NPU inference chain.
 *
 * Measures per-frame stage costs of the baseline sync chain:
 *   PRE (CPU letterbox) -> SET (rknn_inputs_set copy) -> RUN (rknn_run)
 *   -> GET (rknn_outputs_get) -> POST (yolov8 DFL decode + NMS)
 *
 * Modes:
 *   ./bench_staged <model.rknn> <image.jpg> <iters>                    quick table
 *   ./bench_staged <model.rknn> <image.jpg> <iters> --stability <min>  long-run + thermal log
 *   [--csv <path>] writes per-frame CSV rows
 *
 * Links the musl proxy librknnrt.so (worker spawn is automatic).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "rknn_api.h"

#define OBJ_THRESH 0.25f
#define NMS_THRESH 0.45f
#define IMG_SIZE 640
#define NUM_CLASSES 80
#define MAX_STAGES 6

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

/* ---------------- postprocess (ported from demo.c, det-only) ---------------- */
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
static int8_t* g_i8buf[32]; /* persistent raw int8 output buffers (get-opt path) */

/* quantized-domain POST: raw int8 outputs, dequant on the fly.
 * coarse threshold precomputed in int8 domain: v_i8 >= OBJ_THRESH/scale + zp */
static int detect_post_quant(Det* dets, int max_dets) {
    int n_det = 0;
    int pair = g_n_out / 3;
    for (int b = 0; b < 3; b++) {
        const int8_t* box_t = g_i8buf[b * pair];
        const int8_t* cls_t = g_i8buf[b * pair + 1];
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

static int detect_post(float** outs, Det* dets, int max_dets) {
    int n_det = 0;
    int pair = g_n_out / 3;
    for (int b = 0; b < 3; b++) {
        float* box_t = outs[b * pair];
        float* cls_t = outs[b * pair + 1];
        int grid_h = g_out_attr[b * pair].dims[2], grid_w = g_out_attr[b * pair].dims[3];
        int stride_h = IMG_SIZE / grid_h, stride_w = IMG_SIZE / grid_w;
        for (int y = 0; y < grid_h; y++) {
            for (int x = 0; x < grid_w; x++) {
                /* coarse filter first: scan class scores only; cells below
                 * OBJ_THRESH (the vast majority) skip the 4x softmax16 DFL
                 * decode entirely — this is where ~90% of POST cost lives */
                float best = 0; int bc = -1;
                for (int c = 0; c < NUM_CLASSES; c++) {
                    float v = cls_t[(c * grid_h + y) * grid_w + x];
                    if (v > best) { best = v; bc = c; }
                }
                if (best < OBJ_THRESH) continue;
                float d[4];
                for (int g = 0; g < 4; g++) {
                    float sm[16], acc = 0;
                    for (int bin = 0; bin < 16; bin++)
                        sm[bin] = box_t[((g * 16 + bin) * grid_h + y) * grid_w + x];
                    softmax16(sm, sm);
                    for (int i = 0; i < 16; i++) acc += sm[i] * i;
                    d[g] = acc;
                }
                if (n_det < max_dets) {
                    dets[n_det].x1 = (x + 0.5f - d[0]) * stride_w;
                    dets[n_det].y1 = (y + 0.5f - d[1]) * stride_h;
                    dets[n_det].x2 = (x + 0.5f + d[2]) * stride_w;
                    dets[n_det].y2 = (x + 0.5f + d[3]) * stride_h;
                    dets[n_det].score = best;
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

/* ---------------- letterbox (CPU, nearest — same as demo.c) ---------------- */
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

/* ---------------- percentiles ---------------- */
static int cmp_dbl(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}
static void pct(double* arr, int n, double* avg, double* p50, double* p99) {
    if (n <= 0) { *avg = *p50 = *p99 = 0; return; }
    double s = 0;
    for (int i = 0; i < n; i++) s += arr[i];
    *avg = s / n;
    qsort(arr, n, sizeof(double), cmp_dbl);
    *p50 = arr[(int)(n * 0.50)];
    *p99 = arr[(int)((n - 1) * 0.99)];
}

/* ---------------- thermal zones ---------------- */
#define MAX_ZONES 16
static char zone_path[MAX_ZONES][128];
static char zone_type[MAX_ZONES][64];
static int n_zones;

static void thermal_scan(void) {
    for (int i = 0; i < MAX_ZONES && n_zones < MAX_ZONES; i++) {
        char tp[128], ty[128];
        snprintf(tp, sizeof(tp), "/sys/class/thermal/thermal_zone%d/temp", i);
        snprintf(ty, sizeof(ty), "/sys/class/thermal/thermal_zone%d/type", i);
        FILE* f = fopen(tp, "r");
        if (!f) continue;
        fclose(f);
        f = fopen(ty, "r");
        if (f) { fgets(zone_type[n_zones], sizeof(zone_type[n_zones]), f); fclose(f); }
        zone_type[n_zones][strcspn(zone_type[n_zones], "\n")] = 0;
        snprintf(zone_path[n_zones], sizeof(zone_path[n_zones]), "%s", tp);
        n_zones++;
    }
}

static double zone_temp(int i) {
    FILE* f = fopen(zone_path[i], "r");
    if (!f) return -1;
    int v = -1;
    fscanf(f, "%d", &v);
    fclose(f);
    return v / 1000.0;
}

/* ---------------- main ---------------- */
int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <model.rknn> <image.jpg> <iters> [--stability <min>] [--csv <path>] [--get-int8 0/1]\n", argv[0]);
        return 2;
    }
    const char* model_path = argv[1];
    const char* img_path = argv[2];
    int iters = atoi(argv[3]);
    double stability_min = 0;
    const char* csv_path = NULL;
    int get_int8 = 0;
    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "--stability") && i + 1 < argc) stability_min = atof(argv[++i]);
        else if (!strcmp(argv[i], "--csv") && i + 1 < argc) csv_path = argv[++i];
        else if (!strcmp(argv[i], "--get-int8") && i + 1 < argc) get_int8 = atoi(argv[++i]);
    }

    /* load model from file path (worker reads it directly) */
    rknn_context ctx = 0;
    if (rknn_init(&ctx, (void*)model_path, 0, 0, NULL) < 0) { fprintf(stderr, "rknn_init failed\n"); return 1; }
    rknn_tensor_attr in_attr;
    memset(&in_attr, 0, sizeof(in_attr));
    in_attr.index = 0;
    rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &in_attr, sizeof(in_attr));
    rknn_input_output_num io_num;
    rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    g_n_out = io_num.n_output;
    for (int i = 0; i < g_n_out; i++) {
        memset(&g_out_attr[i], 0, sizeof(g_out_attr[i]));
        g_out_attr[i].index = i;
        rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &g_out_attr[i], sizeof(g_out_attr[i]));
    }
    printf("model: %d inputs, %d outputs\n", io_num.n_input, io_num.n_output);

    /* get-opt path: persistent int8 buffers sized from output attrs */
    size_t i8_total = 0;
    if (get_int8) {
        for (int i = 0; i < g_n_out; i++) {
            g_i8buf[i] = (int8_t*)malloc(g_out_attr[i].size);
            i8_total += g_out_attr[i].size;
        }
        printf("get-opt: want_float=0 prealloc int8, raw size %.2f MB\n", i8_total / 1048576.0);
    }

    int sw, sh, ch;
    unsigned char* src = stbi_load(img_path, &sw, &sh, &ch, 3);
    if (!src) { fprintf(stderr, "load %s failed\n", img_path); return 1; }
    unsigned char* lb = (unsigned char*)malloc((size_t)IMG_SIZE * IMG_SIZE * 3);

    double* t_pre  = (double*)calloc(iters, sizeof(double));
    double* t_set  = (double*)calloc(iters, sizeof(double));
    double* t_run  = (double*)calloc(iters, sizeof(double));
    double* t_get  = (double*)calloc(iters, sizeof(double));
    double* t_post = (double*)calloc(iters, sizeof(double));
    double* t_tot  = (double*)calloc(iters, sizeof(double));

    FILE* csv = csv_path ? fopen(csv_path, "w") : NULL;
    if (csv) fprintf(csv, "idx,pre_ms,set_ms,run_ms,get_ms,post_ms,total_ms,dets\n");

    double deadline = stability_min > 0 ? now_ms() + stability_min * 60e3 : 0;
    int frames = 0, dets_last = 0;
    double wall0 = now_ms();
    thermal_scan();
    FILE* tcsv = NULL;
    if (stability_min > 0) {
        tcsv = fopen("/data/local/tmp/thermal.csv", "w");
        if (tcsv) {
            fprintf(tcsv, "t_s");
            for (int z = 0; z < n_zones; z++) fprintf(tcsv, ",%s", zone_type[z]);
            fprintf(tcsv, "\n");
        }
        printf("thermal zones (%d):", n_zones);
        for (int z = 0; z < n_zones; z++) printf(" %s", zone_type[z]);
        printf("\n");
    }

    int64_t next_thermal = 0;
    for (frames = 0; frames < iters; frames++) {
        if (deadline && now_ms() >= deadline) break;
        double t0 = now_ms();
        letterbox(src, sw, sh, lb);
        double t1 = now_ms();

        rknn_input inputs[1];
        memset(inputs, 0, sizeof(inputs));
        inputs[0].index = 0;
        inputs[0].type = RKNN_TENSOR_UINT8;
        inputs[0].fmt = RKNN_TENSOR_NHWC;
        inputs[0].buf = lb;
        inputs[0].size = (uint32_t)(IMG_SIZE * IMG_SIZE * 3);
        if (rknn_inputs_set(ctx, 1, inputs) != RKNN_SUCC) { fprintf(stderr, "inputs_set failed\n"); return 1; }
        double t2 = now_ms();

        if (rknn_run(ctx, NULL) != RKNN_SUCC) { fprintf(stderr, "run failed\n"); return 1; }
        double t3 = now_ms();

        rknn_output outputs[32];
        memset(outputs, 0, sizeof(outputs));
        if (get_int8) {
            for (int i = 0; i < g_n_out; i++) {
                outputs[i].want_float = 0;
                outputs[i].is_prealloc = 1;
                outputs[i].index = i;
                outputs[i].buf = g_i8buf[i];
                outputs[i].size = g_out_attr[i].size;
            }
            if (rknn_outputs_get(ctx, g_n_out, outputs, NULL) != RKNN_SUCC) { fprintf(stderr, "outputs_get failed\n"); return 1; }
        } else {
            for (int i = 0; i < g_n_out; i++) {
                outputs[i].want_float = 1;
                outputs[i].index = i;
            }
            if (rknn_outputs_get(ctx, g_n_out, outputs, NULL) != RKNN_SUCC) { fprintf(stderr, "outputs_get failed\n"); return 1; }
        }
        double t4 = now_ms();

        Det dets[512];
        if (get_int8) {
            dets_last = detect_post_quant(dets, 512);
        } else {
            float* outs[32];
            for (int i = 0; i < g_n_out; i++) outs[i] = outputs[i].buf;
            dets_last = detect_post(outs, dets, 512);
            for (int i = 0; i < g_n_out; i++) free(outputs[i].buf);
        }
        double t5 = now_ms();

        t_pre[frames]  = t1 - t0;
        t_set[frames]  = t2 - t1;
        t_run[frames]  = t3 - t2;
        t_get[frames]  = t4 - t3;
        t_post[frames] = t5 - t4;
        t_tot[frames]  = t5 - t0;
        if (csv) fprintf(csv, "%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d\n",
                         frames, t_pre[frames], t_set[frames], t_run[frames], t_get[frames], t_post[frames], t_tot[frames], dets_last);

        if (tcsv && now_ms() >= next_thermal) {
            fprintf(tcsv, "%.1f", (now_ms() - wall0) / 1e3);
            for (int z = 0; z < n_zones; z++) fprintf(tcsv, ",%.1f", zone_temp(z));
            fprintf(tcsv, "\n");
            next_thermal = now_ms() + 1000;
        }
    }
    double wall_ms = now_ms() - wall0;
    if (tcsv) fclose(tcsv);

    static const char* names[MAX_STAGES] = { "PRE", "SET", "RUN", "GET", "POST", "TOTAL" };
    double* arrs[MAX_STAGES] = { t_pre, t_set, t_run, t_get, t_post, t_tot };
    printf("\n=== staged timing (%d frames, %.1f s wall, e2e %.1f FPS, last dets=%d) ===\n",
           frames, wall_ms / 1e3, frames * 1000.0 / wall_ms, dets_last);
    printf("%-6s %9s %9s %9s %9s\n", "stage", "avg(ms)", "p50(ms)", "p99(ms)", "share%");
    double total_avg = 0;
    double avgs[MAX_STAGES];
    for (int s = 0; s < MAX_STAGES; s++) {
        double a, p50, p99;
        pct(arrs[s], frames, &a, &p50, &p99);
        avgs[s] = a;
        if (s < MAX_STAGES - 1) total_avg += a;
        printf("%-6s %9.3f %9.3f %9.3f\n", names[s], a, p50, p99);
    }
    printf("RUN share %.1f%% of frame | IPC+copy overhead (SET+GET) = %.3f ms\n",
           avgs[2] * 100.0 / (avgs[5] ? avgs[5] : 1), avgs[1] + avgs[3]);

    if (csv) { fclose(csv); printf("csv: %s\n", csv_path); }
    rknn_destroy(ctx);
    free(src);
    free(lb);
    free(t_pre); free(t_set); free(t_run); free(t_get); free(t_post); free(t_tot);
    return 0;
}
