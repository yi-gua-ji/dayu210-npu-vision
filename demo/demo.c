/*
 * DAYU210 NPU demo: run detection / segmentation / classification
 * on-device and draw results onto output images.
 *
 * Usage:
 *   ./demo_detect  <model.rknn> <in.jpg> <out.jpg>   (yolov8n)
 *   ./demo_seg     <model.rknn> <in.jpg> <out.jpg>   (yolov8s-seg)
 *   ./demo_cls     <model.rknn> <in.jpg> <synset.txt> (mobilenetv2)
 *
 * Links the musl proxy librknnrt.so; the proxy spawns the shim-injected
 * glibc worker automatically.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "rknn_api.h"

#define OBJ_THRESH 0.25f
#define NMS_THRESH 0.45f
#define IMG_SIZE 640

static const char* COCO[] = {
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck",
    "boat", "traffic light", "fire hydrant", "stop sign", "parking meter", "bench",
    "bird", "cat", "dog", "horse", "sheep", "cow", "elephant", "bear", "zebra",
    "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
    "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove",
    "skateboard", "surfboard", "tennis racket", "bottle", "wine glass", "cup",
    "fork", "knife", "spoon", "bowl", "banana", "apple", "sandwich", "orange",
    "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair", "couch",
    "potted plant", "bed", "dining table", "toilet", "tv", "laptop", "mouse",
    "remote", "keyboard", "cell phone", "microwave", "oven", "toaster", "sink",
    "refrigerator", "book", "clock", "vase", "scissors", "teddy bear",
    "hair drier", "toothbrush"};
#define NUM_CLASSES 80

static double now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, 0);
    return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

/* ---------- image utils ---------- */
static void draw_rect(unsigned char* img, int W, int H, int x1, int y1, int x2, int y2,
                      int r, int g, int b, int thick) {
    for (int t = 0; t < thick; t++) {
        int xa1 = x1 + t, xa2 = x2 - t, ya1 = y1 + t, ya2 = y2 - t;
        if (xa1 > xa2 || ya1 > ya2) break;
        for (int x = xa1; x <= xa2; x++) {
            if (ya1 >= 0 && ya1 < H) { int i = (ya1 * W + x) * 3; img[i]=r; img[i+1]=g; img[i+2]=b; }
            if (ya2 >= 0 && ya2 < H) { int i = (ya2 * W + x) * 3; img[i]=r; img[i+1]=g; img[i+2]=b; }
        }
        for (int y = ya1; y <= ya2; y++) {
            if (xa1 >= 0 && xa1 < W) { int i = (y * W + xa1) * 3; img[i]=r; img[i+1]=g; img[i+2]=b; }
            if (xa2 >= 0 && xa2 < W) { int i = (y * W + xa2) * 3; img[i]=r; img[i+1]=g; img[i+2]=b; }
        }
    }
}

static void draw_mask_blend(unsigned char* img, int W, int H,
                            unsigned char* mask640, int r, int g, int b,
                            float scale, int pad_x, int pad_y) {
    /* mask640: IMG_SIZE x IMG_SIZE, 255 where inside mask */
    for (int y = 0; y < IMG_SIZE; y += 2) {
        for (int x = 0; x < IMG_SIZE; x += 2) {
            if (!mask640[y * IMG_SIZE + x]) continue;
            int ox = (int)((x - pad_x) / scale);
            int oy = (int)((y - pad_y) / scale);
            for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
                int px = ox + dx, py = oy + dy;
                if (px < 0 || px >= W || py < 0 || py >= H) continue;
                int i = (py * W + px) * 3;
                img[i]     = (unsigned char)(img[i]     * 0.55f + r * 0.45f);
                img[i + 1] = (unsigned char)(img[i + 1] * 0.55f + g * 0.45f);
                img[i + 2] = (unsigned char)(img[i + 2] * 0.55f + b * 0.45f);
            }
        }
    }
}

static void class_color(int id, int* r, int* g, int* b) {
    /* ultralytics palette (RGB), same as rknn_model_zoo */
    static const unsigned int pal[20] = {
        0xFF3838, 0xFF9D97, 0xFF701F, 0xFFB21D, 0xCFD231, 0x48F90A, 0x92CC17, 0x3DDB86,
        0x1A9334, 0x00D4BB, 0x2C99A8, 0x00C2FF, 0x344593, 0x6473FF, 0x0018EC, 0x8438FF,
        0x520085, 0xCB38FF, 0xFF95C8, 0xFF37C7};
    unsigned int c = pal[id % 20];
    *r = (int)((c >> 16) & 0xFF);
    *g = (int)((c >> 8) & 0xFF);
    *b = (int)(c & 0xFF);
}

/* letterbox: resize keeping aspect, pad with (0,0,0), returns scale and pads */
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

static void get_letterbox_params(int sw, int sh, float* scale, int* pad_x, int* pad_y) {
    *scale = (float)IMG_SIZE / (sw > sh ? sw : sh);
    *pad_x = (IMG_SIZE - (int)(sw * *scale)) / 2;
    *pad_y = (IMG_SIZE - (int)(sh * *scale)) / 2;
}

/* ---------- rknn helper ---------- */
static rknn_context g_ctx;
static rknn_tensor_attr g_in, g_out[32];
static int g_n_out;

static int rknn_load(const char* model_path) {
    int ret = rknn_init(&g_ctx, (void*)model_path, 0, 0, NULL);
    if (ret < 0) { printf("rknn_init failed! ret=%d\n", ret); return -1; }
    g_in.index = 0;
    ret = rknn_query(g_ctx, RKNN_QUERY_INPUT_ATTR, &g_in, sizeof(g_in));
    if (ret < 0) { printf("query input attr failed!\n"); return -1; }
    rknn_input_output_num io_num;
    ret = rknn_query(g_ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret < 0) { printf("query io num failed!\n"); return -1; }
    g_n_out = io_num.n_output;
    for (int i = 0; i < g_n_out; i++) {
        g_out[i].index = i;
        rknn_query(g_ctx, RKNN_QUERY_OUTPUT_ATTR, &g_out[i], sizeof(g_out[i]));
    }
    printf("model loaded: %d inputs, %d outputs\n", io_num.n_input, io_num.n_output);
    for (int i = 0; i < g_n_out && i < 4; i++) {
        printf("  out[%d] dims=[%d", i, g_out[i].dims[0]);
        for (int d = 1; d < g_out[i].n_dims; d++) printf(",%d", g_out[i].dims[d]);
        printf("] fmt=%d type=%d\n", g_out[i].fmt, g_out[i].type);
    }
    return 0;
}

static int rknn_run_img(unsigned char* img, int w, int h, float** outs) {
    rknn_input inputs[1];
    memset(inputs, 0, sizeof(inputs));
    inputs[0].index = 0;
    inputs[0].type = RKNN_TENSOR_UINT8;
    inputs[0].fmt = RKNN_TENSOR_NHWC;
    inputs[0].buf = img;
    inputs[0].size = (uint32_t)(w * h * 3);
    if (rknn_inputs_set(g_ctx, 1, inputs) < 0) return -1;

    if (rknn_run(g_ctx, NULL) < 0) return -1;

    rknn_output outputs[32];
    memset(outputs, 0, sizeof(outputs));
    for (int i = 0; i < g_n_out; i++) {
        outputs[i].want_float = 1;
        outputs[i].index = i;
    }
    if (rknn_outputs_get(g_ctx, g_n_out, outputs, NULL) < 0) return -1;
    for (int i = 0; i < g_n_out; i++) outs[i] = outputs[i].buf;
    return 0;
}

/* ----- detection postprocess (ported from rknn_model_zoo yolov8.py) ----- */
typedef struct { float x1, y1, x2, y2, score; int cls; } Det;

static void softmax16(const float* in, float* out) {
    float m = in[0];
    for (int i = 1; i < 16; i++) if (in[i] > m) m = in[i];
    float s = 0;
    for (int i = 0; i < 16; i++) { out[i] = expf(in[i] - m); s += out[i]; }
    for (int i = 0; i < 16; i++) out[i] /= s;
}

static void nms(Det* dets, int n, int* keep, int* n_keep) {
    int order[512];
    *n_keep = 0;
    int used[512];
    for (int i = 0; i < n; i++) used[i] = 0;
    for (int i = 0; i < n; i++) order[i] = i;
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

/* per-detection seg coefficient storage */
static float g_segcoef[512][32];
static int g_seg_branch[512];

static int detect_post_full(float** outs, int n_out, Det* dets, int max_dets, int with_seg) {
    int n_det = 0;
    int pair = n_out / 3;
    (void)with_seg;
    for (int b = 0; b < 3; b++) {
        float* box_t = outs[b * pair];
        float* cls_t = outs[b * pair + 1];
        float* seg_t = with_seg ? outs[b * pair + 3] : NULL;
        int grid_h = g_out[b * pair].dims[2], grid_w = g_out[b * pair].dims[3];
        int stride_h = IMG_SIZE / grid_h, stride_w = IMG_SIZE / grid_w;
        /* output buffers are NCHW (verified: board first8 == PC simulator NCHW first8) */
        for (int y = 0; y < grid_h; y++) {
            for (int x = 0; x < grid_w; x++) {
                float d[4];
                for (int g = 0; g < 4; g++) {
                    float sm[16], acc = 0;
                    for (int bin = 0; bin < 16; bin++)
                        sm[bin] = box_t[((g * 16 + bin) * grid_h + y) * grid_w + x];
                    softmax16(sm, sm);
                    for (int i = 0; i < 16; i++) acc += sm[i] * i;
                    d[g] = acc;
                }
                float best = 0; int bc = -1;
                for (int c = 0; c < NUM_CLASSES; c++) {
                    float v = cls_t[(c * grid_h + y) * grid_w + x];
                    if (v > best) { best = v; bc = c; }
                }
                if (best >= OBJ_THRESH && n_det < max_dets) {
                    dets[n_det].x1 = (x + 0.5f - d[0]) * stride_w;
                    dets[n_det].y1 = (y + 0.5f - d[1]) * stride_h;
                    dets[n_det].x2 = (x + 0.5f + d[2]) * stride_w;
                    dets[n_det].y2 = (y + 0.5f + d[3]) * stride_h;
                    dets[n_det].score = best;
                    dets[n_det].cls = bc;
                    if (seg_t)
                        for (int k = 0; k < 32; k++)
                            g_segcoef[n_det][k] = seg_t[(k * grid_h + y) * grid_w + x];
                    g_seg_branch[n_det] = b;
                    n_det++;
                }
            }
        }
    }
    /* per-class NMS */
    int keep[512], n_keep = 0;
    Det tmp[512];
    int n = n_det;
    nms(dets, n, keep, &n_keep);
    for (int i = 0; i < n_keep; i++) tmp[i] = dets[keep[i]];
    memcpy(dets, tmp, sizeof(Det) * n_keep);
    for (int i = 0; i < n_keep; i++) {
        int old = keep[i];
        if (with_seg) memcpy(g_segcoef[i], g_segcoef[old], sizeof(g_segcoef[0]));
        /* branch bookkeeping not needed after mask compute below */
    }
    return n_keep;
}

/* ================= detection demo ================= */
static int run_detect(const char* model, const char* inimg, const char* outimg) {
    int sw, sh, ch;
    unsigned char* src = stbi_load(inimg, &sw, &sh, &ch, 3);
    if (!src) { printf("load %s failed\n", inimg); return -1; }
    if (rknn_load(model) < 0) return -1;

    unsigned char* lb = malloc((size_t)IMG_SIZE * IMG_SIZE * 3);
    letterbox(src, sw, sh, lb);

    float* outs[32];
    if (rknn_run_img(lb, IMG_SIZE, IMG_SIZE, outs) < 0) return -1;
    if (getenv("DEMO_DEBUG")) {
        printf("box_t[0..7]: %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
               outs[0][0], outs[0][1], outs[0][2], outs[0][3], outs[0][4], outs[0][5], outs[0][6], outs[0][7]);
        printf("cls_t[0..7]: %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
               outs[1][0], outs[1][1], outs[1][2], outs[1][3], outs[1][4], outs[1][5], outs[1][6], outs[1][7]);
        printf("sum_t[0..3]: %.4f %.4f %.4f %.4f\n",
               outs[2][0], outs[2][1], outs[2][2], outs[2][3]);
    }

    Det dets[512];
    int n = detect_post_full(outs, g_n_out, dets, 512, 0);

    float scale; int pad_x, pad_y;
    get_letterbox_params(sw, sh, &scale, &pad_x, &pad_y);

    printf("\n--- detection results (%d) ---\n", n);
    for (int i = 0; i < n; i++) {
        int x1 = (int)((dets[i].x1 - pad_x) / scale);
        int y1 = (int)((dets[i].y1 - pad_y) / scale);
        int x2 = (int)((dets[i].x2 - pad_x) / scale);
        int y2 = (int)((dets[i].y2 - pad_y) / scale);
        if (x1 < 0) x1 = 0; if (y1 < 0) y1 = 0;
        if (x2 >= sw) x2 = sw - 1; if (y2 >= sh) y2 = sh - 1;
        int r, g, b; class_color(dets[i].cls, &r, &g, &b);
        draw_rect(src, sw, sh, x1, y1, x2, y2, r, g, b, 3);
        printf("  %-14s %.2f  box=[%d,%d,%d,%d]\n", COCO[dets[i].cls], dets[i].score, x1, y1, x2, y2);
    }
    stbi_write_jpg(outimg, sw, sh, 3, src, 90);
    printf("saved: %s\n", outimg);

    free(lb); stbi_image_free(src);
    return 0;
}

/* ================= segmentation demo ================= */
static int run_seg(const char* model, const char* inimg, const char* outimg) {
    int sw, sh, ch;
    unsigned char* src = stbi_load(inimg, &sw, &sh, &ch, 3);
    if (!src) { printf("load %s failed\n", inimg); return -1; }
    if (rknn_load(model) < 0) return -1;

    unsigned char* lb = malloc((size_t)IMG_SIZE * IMG_SIZE * 3);
    letterbox(src, sw, sh, lb);

    float* outs[32];
    if (rknn_run_img(lb, IMG_SIZE, IMG_SIZE, outs) < 0) return -1;

    if (getenv("DEMO_DEBUG")) {
        /* layout fingerprints: compare with PC simulator to identify NCHW vs NHWC */
        printf("seg_t[0..15]:");
        for (int i = 0; i < 16; i++) printf(" %.3f", outs[3][i]);
        printf("\nproto[0..7]:");
        for (int i = 0; i < 8; i++) printf(" %.3f", outs[g_n_out - 1][i]);
        printf("\n");
        float* s = outs[3];
        int total = 80 * 80 * 32, cmin = 0;
        for (int i = 0; i < total; i++) if (s[i] < -1.5f) cmin++;
        printf("seg_t: total=%d const-min-frac=%.3f\n", total, (float)cmin / total);
        printf("seg_t samples: off100=%.3f off1718=%.3f off2920=%.3f off6400=%.3f off100000=%.3f off200000=%.3f\n",
               s[100], s[1718], s[2920], s[6400], s[100000], s[200000 < total ? 200000 : total - 1]);
        for (int i = 0; i < g_n_out; i++)
            printf("out[%d] scale=%.6f zp=%d\n", i, g_out[i].scale, g_out[i].zp);
    }

    /* proto = last output [1,32,ph,pw] */
    float* proto = outs[g_n_out - 1];
    int ph = g_out[g_n_out - 1].dims[2], pw = g_out[g_n_out - 1].dims[3];
    int nproto = g_out[g_n_out - 1].dims[1]; /* 32 */

    Det dets[512];
    int n = detect_post_full(outs, g_n_out, dets, 512, 1);

    float scale; int pad_x, pad_y;
    get_letterbox_params(sw, sh, &scale, &pad_x, &pad_y);

    unsigned char* mask640 = malloc((size_t)IMG_SIZE * IMG_SIZE);
    printf("\n--- segmentation results (%d) ---\n", n);
    for (int i = 0; i < n; i++) {
        /* mask = sigmoid(segcoef . proto) at 160x160, upsample, crop, threshold */
        memset(mask640, 0, (size_t)IMG_SIZE * IMG_SIZE);
        for (int y = 0; y < IMG_SIZE; y++) {
            for (int x = 0; x < IMG_SIZE; x++) {
                /* map 640 coords back into proto grid (mask computed in letterbox space) */
                int px = (int)(x * pw / IMG_SIZE), py = (int)(y * ph / IMG_SIZE);
                if (px >= pw) px = pw - 1; if (py >= ph) py = ph - 1;
                float acc = 0;
                for (int k = 0; k < nproto; k++)
                    acc += g_segcoef[i][k] * proto[(k * ph + py) * pw + px];
                float s = 1.0f / (1.0f + expf(-acc));
                int in_box = x >= dets[i].x1 && x < dets[i].x2 && y >= dets[i].y1 && y < dets[i].y2;
                mask640[y * IMG_SIZE + x] = (s > 0.5f && in_box) ? 255 : 0;
            }
        }
        int r, g, b; class_color(dets[i].cls, &r, &g, &b);
        if (getenv("DEMO_DEBUG")) {
            int mcount = 0;
            for (int yy = 0; yy < IMG_SIZE; yy++)
                for (int xx = 0; xx < IMG_SIZE; xx++)
                    if (mask640[yy * IMG_SIZE + xx]) mcount++;
            printf("  mask px=%d segcoef[0..3]=%.3f %.3f %.3f %.3f\n", mcount,
                   g_segcoef[i][0], g_segcoef[i][1], g_segcoef[i][2], g_segcoef[i][3]);
        }
        draw_mask_blend(src, sw, sh, mask640, r, g, b, scale, pad_x, pad_y);
        int x1 = (int)((dets[i].x1 - pad_x) / scale);
        int y1 = (int)((dets[i].y1 - pad_y) / scale);
        int x2 = (int)((dets[i].x2 - pad_x) / scale);
        int y2 = (int)((dets[i].y2 - pad_y) / scale);
        if (x1 < 0) x1 = 0; if (y1 < 0) y1 = 0;
        if (x2 >= sw) x2 = sw - 1; if (y2 >= sh) y2 = sh - 1;
        draw_rect(src, sw, sh, x1, y1, x2, y2, r, g, b, 2);
        printf("  %-14s %.2f  box=[%d,%d,%d,%d]\n", COCO[dets[i].cls], dets[i].score, x1, y1, x2, y2);
    }
    stbi_write_jpg(outimg, sw, sh, 3, src, 90);
    printf("saved: %s\n", outimg);

    free(mask640); free(lb); stbi_image_free(src);
    return 0;
}

/* ================= classification demo ================= */
static int run_cls(const char* model, const char* inimg, const char* synset) {
    int sw, sh, ch;
    unsigned char* src = stbi_load(inimg, &sw, &sh, &ch, 3);
    if (!src) { printf("load %s failed\n", inimg); return -1; }
    if (rknn_load(model) < 0) return -1;

    /* input dims may be reported NCHW [1,3,S,S] or NHWC [1,S,S,3] */
    int isz = g_in.dims[1] == 3 ? g_in.dims[2] : g_in.dims[1];
    unsigned char* in = malloc((size_t)isz * isz * 3);
    /* simple resize */
    for (int y = 0; y < isz; y++) {
        int sy = y * sh / isz; if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < isz; x++) {
            int sx = x * sw / isz; if (sx >= sw) sx = sw - 1;
            memcpy(in + (y * isz + x) * 3, src + (sy * sw + sx) * 3, 3);
        }
    }

    float* outs[32];
    if (rknn_run_img(in, isz, isz, outs) < 0) return -1;

    int ncls = g_out[0].dims[g_out[0].n_dims - 1];
    float* logits = outs[0];

    /* top-5 */
    printf("\n--- classification top-5 (%d classes) ---\n", ncls);
    for (int t = 0; t < 5; t++) {
        int best = -1; float bv = -1e30f;
        for (int i = 0; i < ncls; i++) if (logits[i] > bv) { bv = logits[i]; best = i; }
        if (best < 0) break;
        logits[best] = -1e30f;
        printf("  #%d score=%.4f", best, bv);
        if (synset) {
            FILE* f = fopen(synset, "r");
            if (f) {
                char line[256]; int idx = 0;
                int want = (ncls == 1001) ? best - 1 : best;
                while (fgets(line, sizeof(line), f)) {
                    if (idx == want) { line[strcspn(line, "\r\n")] = 0; printf(" %s", line); break; }
                    idx++;
                }
                fclose(f);
            }
        }
        printf("\n");
    }
    stbi_image_free(src); free(in);
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        printf("usage:\n");
        printf("  %s detect <model.rknn> <in.jpg> <out.jpg>\n", argv[0]);
        printf("  %s seg    <model.rknn> <in.jpg> <out.jpg>\n", argv[0]);
        printf("  %s cls    <model.rknn> <in.jpg> [synset.txt]\n", argv[0]);
        return 1;
    }
    double t0 = now_ms();
    int rc;
    if (!strcmp(argv[1], "detect")) rc = run_detect(argv[2], argv[3], argv[4]);
    else if (!strcmp(argv[1], "seg")) rc = run_seg(argv[2], argv[3], argv[4]);
    else if (!strcmp(argv[1], "cls")) rc = run_cls(argv[2], argv[3], argc > 4 ? argv[4] : NULL);
    else { printf("unknown mode %s\n", argv[1]); return 1; }
    printf("total time: %.1f ms\n", now_ms() - t0);
    rknn_destroy(g_ctx);
    return rc;
}
