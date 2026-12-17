/*
 * vision_core: NPU inference + postprocess + annotate + JPEG encode.
 * Ported from D:\rbq\RunHe\demo\demo.c — detection decode is NCHW
 * (verified against PC simulator, see DAYU210部署实战日志.md 坑⑬).
 */
#define _GNU_SOURCE
#include <cstring>
#include <cmath>
#include <ctime>
#include <sys/time.h>
#include <vector>
#include <string>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "rknn_api.h"
#include "vision_core.h"
#include <hilog/log.h>
#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x3200
#define LOG_TAG "RknnVisionCore"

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

static std::vector<std::string> g_synset;
void vision_set_synset(const std::vector<std::string>& labels) { g_synset = labels; }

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
    static const unsigned int pal[20] = {
        0xFF3838, 0xFF9D97, 0xFF701F, 0xFFB21D, 0xCFD231, 0x48F90A, 0x92CC17, 0x3DDB86,
        0x1A9334, 0x00D4BB, 0x2C99A8, 0x00C2FF, 0x344593, 0x6473FF, 0x0018EC, 0x8438FF,
        0x520085, 0xCB38FF, 0xFF95C8, 0xFF37C7};
    unsigned int c = pal[id % 20];
    *r = (int)((c >> 16) & 0xFF);
    *g = (int)((c >> 8) & 0xFF);
    *b = (int)(c & 0xFF);
}

static void letterbox(unsigned char* src, int sw, int sh, unsigned char* dst, int dst_size) {
    float scale = (float)dst_size / (sw > sh ? sw : sh);
    int nw = (int)(sw * scale), nh = (int)(sh * scale);
    int pad_x = (dst_size - nw) / 2, pad_y = (dst_size - nh) / 2;
    memset(dst, 0, (size_t)dst_size * dst_size * 3);
    for (int y = 0; y < nh; y++) {
        int sy = (int)(y / scale); if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < nw; x++) {
            int sx = (int)(x / scale); if (sx >= sw) sx = sw - 1;
            memcpy(dst + ((y + pad_y) * dst_size + x + pad_x) * 3,
                   src + (sy * sw + sx) * 3, 3);
        }
    }
}

static void get_letterbox_params(int sw, int sh, int dst_size, float* scale, int* pad_x, int* pad_y) {
    *scale = (float)dst_size / (sw > sh ? sw : sh);
    *pad_x = (dst_size - (int)(sw * *scale)) / 2;
    *pad_y = (dst_size - (int)(sh * *scale)) / 2;
}

/* letterbox with configurable pad color (RetinaFace uses 114 gray) */
static void letterbox_pad(unsigned char* src, int sw, int sh, unsigned char* dst,
                          int dst_size, int pad_color) {
    float scale = (float)dst_size / (sw > sh ? sw : sh);
    int nw = (int)(sw * scale), nh = (int)(sh * scale);
    int pad_x = (dst_size - nw) / 2, pad_y = (dst_size - nh) / 2;
    memset(dst, pad_color, (size_t)dst_size * dst_size * 3);
    for (int y = 0; y < nh; y++) {
        int sy = (int)(y / scale); if (sy >= sh) sy = sh - 1;
        for (int x = 0; x < nw; x++) {
            int sx = (int)(x / scale); if (sx >= sw) sx = sw - 1;
            memcpy(dst + ((y + pad_y) * dst_size + x + pad_x) * 3,
                   src + (sy * sw + sx) * 3, 3);
        }
    }
}

static void get_letterbox_params_pad(int sw, int sh, int dst_size, float* scale,
                                     int* pad_x, int* pad_y) {
    get_letterbox_params(sw, sh, dst_size, scale, pad_x, pad_y);
}

/* filled small square "point" marker */
static void draw_point(unsigned char* img, int W, int H, int x, int y,
                       int r, int g, int b, int rad) {
    for (int dy = -rad; dy <= rad; dy++)
        for (int dx = -rad; dx <= rad; dx++) {
            int px = x + dx, py = y + dy;
            if (px < 0 || px >= W || py < 0 || py >= H) continue;
            int i = (py * W + px) * 3;
            img[i] = r; img[i + 1] = g; img[i + 2] = b;
        }
}

/* ---------- RetinaFace (face detect + 5 landmarks) ----------
 * Ported from rknn_model_zoo/examples/RetinaFace/python/RetinaFace.py
 * (PriorBox / box_decode / decode_landm, variances 0.1/0.2, 320x320). */
static std::vector<float> g_face_priors;  /* (N,4) cx,cy,s_kx,s_ky */

static void retinaface_init_priors(int size) {
    if (!g_face_priors.empty()) return;
    const int min_sizes[3][2] = {{16, 32}, {64, 128}, {256, 512}};
    const int steps[3] = {8, 16, 32};
    for (int k = 0; k < 3; k++) {
        int fm = (size + steps[k] - 1) / steps[k];
        for (int i = 0; i < fm; i++) {
            for (int j = 0; j < fm; j++) {
                for (int m = 0; m < 2; m++) {
                    float s_kx = (float)min_sizes[k][m] / size;
                    float s_ky = (float)min_sizes[k][m] / size;
                    float cx = (j + 0.5f) * steps[k] / size;
                    float cy = (i + 0.5f) * steps[k] / size;
                    g_face_priors.push_back(cx);
                    g_face_priors.push_back(cy);
                    g_face_priors.push_back(s_kx);
                    g_face_priors.push_back(s_ky);
                }
            }
        }
    }
}

typedef struct { float x1, y1, x2, y2, score; float lm[10]; } FaceDet;

static void nms_face(FaceDet* dets, int n, float thr, int* keep, int* n_keep) {
    int order[256];
    static int used[256];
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
            if (used[b]) continue;
            float xx1 = dets[a].x1 > dets[b].x1 ? dets[a].x1 : dets[b].x1;
            float yy1 = dets[a].y1 > dets[b].y1 ? dets[a].y1 : dets[b].y1;
            float xx2 = dets[a].x2 < dets[b].x2 ? dets[a].x2 : dets[b].x2;
            float yy2 = dets[a].y2 < dets[b].y2 ? dets[a].y2 : dets[b].y2;
            float w = xx2 - xx1 + 1.0f, h = yy2 - yy1 + 1.0f;
            if (w <= 0 || h <= 0) continue;
            float ovr = w * h / ((dets[a].x2 - dets[a].x1 + 1) * (dets[a].y2 - dets[a].y1 + 1) +
                                 (dets[b].x2 - dets[b].x1 + 1) * (dets[b].y2 - dets[b].y1 + 1) - w * h);
            if (ovr > thr) used[b] = 1;
        }
    }
}

/* ---------- MediaPipe hand pipeline (two-stage) ----------
 * Ported from NpuPerf/hand_models/palm_sim.py (verified on simulator).
 * detector: 192x192 -> regressors(2016,18) + classificators(2016,1)
 * landmark: 224x224 -> coords(63) + hand_score(1) + handedness(1) + world(63) */
#define HAND_DET_SIZE 192
#define HAND_LMK_SIZE 224

static std::vector<float> g_hand_anchors; /* (2016,4) normalized cx,cy,1,1 */

static void hand_init_anchors(void) {
    if (!g_hand_anchors.empty()) return;
    const int strides[4] = {8, 16, 16, 16};
    const float min_scale = 0.1484375f, max_scale = 0.75f;
    /* same-stride groups: scale list per position (with interpolated anchors) */
    float group_scales[8][8];
    int group_cnt[8], n_groups = 0;
    int layer_id = 0;
    while (layer_id < 4) {
        int last = layer_id, cnt = 0;
        while (last < 4 && strides[last] == strides[layer_id]) {
            float s = min_scale + (max_scale - min_scale) * last / 3.0f;
            group_scales[n_groups][cnt++] = s;
            float s_next = (last == 3) ? 1.0f
                : min_scale + (max_scale - min_scale) * (last + 1) / 3.0f;
            group_scales[n_groups][cnt++] = sqrtf(s * s_next);
            last++;
        }
        group_cnt[n_groups] = cnt;
        n_groups++;
        layer_id = last;
    }
    /* group 0: stride 8, group 1: stride 16 (merged layers 1..3) */
    for (int g = 0; g < n_groups; g++) {
        int stride = (g == 0) ? 8 : 16;
        int fm = (HAND_DET_SIZE + stride - 1) / stride;   /* 24 or 12 */
        for (int y = 0; y < fm; y++) {
            for (int x = 0; x < fm; x++) {
                for (int k = 0; k < group_cnt[g]; k++) {
                    (void)group_scales[g][k]; /* fixed_anchor_size: only centers matter */
                    g_hand_anchors.push_back((x + 0.5f) / fm);
                    g_hand_anchors.push_back((y + 0.5f) / fm);
                    g_hand_anchors.push_back(1.0f);
                    g_hand_anchors.push_back(1.0f);
                }
            }
        }
    }
}

/* ---------- detection postprocess (NCHW) ---------- */
typedef struct { float x1, y1, x2, y2, score; int cls; } Det;
typedef struct { float v[32]; } SegCoef;

static void softmax16(const float* in, float* out) {
    float m = in[0];
    for (int i = 1; i < 16; i++) if (in[i] > m) m = in[i];
    float s = 0;
    for (int i = 0; i < 16; i++) { out[i] = expf(in[i] - m); s += out[i]; }
    for (int i = 0; i < 16; i++) out[i] /= s;
}

static void nms(Det* dets, int n, int* keep, int* n_keep) {
    int order[512];
    static int used[512];
    *n_keep = 0;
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

static SegCoef g_segcoef[512];

/* decode yolov8 outputs (NCHW). n_out = 9 (detect) or 13 (seg). */
static int detect_post_full(float** outs, int n_out, Det* dets, int max_dets,
                            const std::vector<rknn_tensor_attr>& out_attrs, int with_seg) {
    int n_det = 0;
    int pair = n_out / 3;
    for (int b = 0; b < 3; b++) {
        float* box_t = outs[b * pair];
        float* cls_t = outs[b * pair + 1];
        float* seg_t = with_seg ? outs[b * pair + 3] : nullptr;
        int grid_h = out_attrs[b * pair].dims[2], grid_w = out_attrs[b * pair].dims[3];
        int stride_h = IMG_SIZE / grid_h, stride_w = IMG_SIZE / grid_w;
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
                            g_segcoef[n_det].v[k] = seg_t[(k * grid_h + y) * grid_w + x];
                    n_det++;
                }
            }
        }
    }
    int keep[512], n_keep = 0;
    Det tmp[512];
    SegCoef tmpc[512];
    nms(dets, n_det, keep, &n_keep);
    for (int i = 0; i < n_keep; i++) {
        tmp[i] = dets[keep[i]];
        tmpc[i] = g_segcoef[keep[i]];
    }
    memcpy(dets, tmp, sizeof(Det) * n_keep);
    memcpy(g_segcoef, tmpc, sizeof(SegCoef) * n_keep);
    return n_keep;
}

/* ---------- JPEG memory writer ---------- */
typedef struct { std::vector<uint8_t>* buf; } JpegMem;
static void jpeg_write_cb(void* ctx, void* data, int len) {
    JpegMem* m = (JpegMem*)ctx;
    const uint8_t* p = (const uint8_t*)data;
    m->buf->insert(m->buf->end(), p, p + len);
}

/* 火焰模式域适配: 灰世界白平衡 + gamma 1.4 压暗（板端 sensor 对火过曝发白，
 * PC 实验证明检出率 34% -> 59%） */
static void fire_domain_adapt(unsigned char* img, int W, int H) {
    size_t n = (size_t)W * H;
    double sumB = 0, sumG = 0, sumR = 0;
    for (size_t i = 0; i < n; i++) { sumB += img[i * 3]; sumG += img[i * 3 + 1]; sumR += img[i * 3 + 2]; }
    double m = (sumB + sumG + sumR) / 3;
    const double kB = m / (sumB + 1e-6), kG = m / (sumG + 1e-6), kR = m / (sumR + 1e-6);
    static unsigned char lut[256];
    static bool lut_init = false;
    if (!lut_init) {
        for (int i = 0; i < 256; i++) {
            double v = pow(i / 255.0, 1.4) * 255.0;
            lut[i] = v < 0 ? 0 : v > 255 ? 255 : (unsigned char)v;
        }
        lut_init = true;
    }
    for (size_t i = 0; i < n; i++) {
        double b = img[i * 3] * kB, g = img[i * 3 + 1] * kG, r = img[i * 3 + 2] * kR;
        img[i * 3]     = lut[b < 0 ? 0 : b > 255 ? 255 : (int)b];
        img[i * 3 + 1] = lut[g < 0 ? 0 : g > 255 ? 255 : (int)g];
        img[i * 3 + 2] = lut[r < 0 ? 0 : r > 255 ? 255 : (int)r];
    }
}

/* ---------- main pipeline (decoded RGB input) ---------- */
static int run_pipeline(rknn_context ctx, const std::vector<rknn_tensor_attr>& in_attrs,
                        const std::vector<rknn_tensor_attr>& out_attrs, int mode,
                        unsigned char* src, int sw, int sh, bool want_jpeg, VisionResult* out,
                        rknn_context ctx2, const std::vector<rknn_tensor_attr>* in_attrs2,
                        const std::vector<rknn_tensor_attr>* out_attrs2) {
    double t0 = now_ms();
    out->rects.clear();
    out->points.clear();

    if (mode == VISION_MODE_FIRE) {
        fire_domain_adapt(src, sw, sh);
    }

    int isz;
    if (mode == VISION_MODE_CLS || mode == VISION_MODE_FACE || mode == VISION_MODE_HAND) {
        isz = (in_attrs[0].dims[1] == 3 ? in_attrs[0].dims[2] : in_attrs[0].dims[1]);
    } else {
        isz = IMG_SIZE;
    }
    unsigned char* lb = (unsigned char*)malloc((size_t)isz * isz * 3);
    if (mode == VISION_MODE_CLS || mode == VISION_MODE_HAND) {
        /* plain resize (classification & mediapipe expect full-frame input) */
        for (int y = 0; y < isz; y++) {
            int sy = y * sh / isz; if (sy >= sh) sy = sh - 1;
            for (int x = 0; x < isz; x++) {
                int sx = x * sw / isz; if (sx >= sw) sx = sw - 1;
                memcpy(lb + (y * isz + x) * 3, src + (sy * sw + sx) * 3, 3);
            }
        }
    } else if (mode == VISION_MODE_FACE) {
        letterbox_pad(src, sw, sh, lb, isz, 114);
    } else {
        letterbox(src, sw, sh, lb, IMG_SIZE);
    }

    /* NPU inference */
    rknn_input inputs[1];
    memset(inputs, 0, sizeof(inputs));
    inputs[0].index = 0;
    inputs[0].type = RKNN_TENSOR_UINT8;
    inputs[0].fmt = RKNN_TENSOR_NHWC;
    inputs[0].buf = lb;
    inputs[0].size = (uint32_t)(isz * isz * 3);
    int ret = rknn_inputs_set(ctx, 1, inputs);
    if (ret == 0) ret = rknn_run(ctx, nullptr);
    if (ret != 0) {
        free(lb);
        out->rc = ret; out->text = "rknn inputs_set/run failed";
        return out->rc;
    }
    int n_out = (int)out_attrs.size();
    std::vector<rknn_output> outs(n_out);
    memset(outs.data(), 0, sizeof(rknn_output) * n_out);
    for (int i = 0; i < n_out; i++) { outs[i].index = i; outs[i].want_float = 1; }
    ret = rknn_outputs_get(ctx, n_out, outs.data(), nullptr);
    if (ret != 0) {
        free(lb);
        out->rc = ret; out->text = "rknn outputs_get failed";
        return out->rc;
    }
    float* optrs[32];
    for (int i = 0; i < n_out; i++) optrs[i] = (float*)outs[i].buf;

    char line[256];
    if (mode == VISION_MODE_FACE) {
        /* ---- RetinaFace decode (prior box + variances 0.1/0.2) ---- */
        retinaface_init_priors(isz);
        int N = out_attrs[0].dims[1];
        const float* loc = optrs[0];
        const float* conf = optrs[1];
        const float* lnd = optrs[2];
        float asp; int ox, oy;
        get_letterbox_params_pad(sw, sh, isz, &asp, &ox, &oy);
        FaceDet fd[256];
        int n_cand = 0;
        for (int i = 0; i < N && n_cand < 256; i++) {
            float score = conf[i * 2 + 1];
            if (score < 0.5f) continue;
            const float* pr = &g_face_priors[i * 4];
            float cx = pr[0] + loc[i * 4 + 0] * 0.1f * pr[2];
            float cy = pr[1] + loc[i * 4 + 1] * 0.1f * pr[3];
            float bw = pr[2] * expf(loc[i * 4 + 2] * 0.2f);
            float bh = pr[3] * expf(loc[i * 4 + 3] * 0.2f);
            FaceDet& d = fd[n_cand];
            d.x1 = ((cx - bw / 2) * isz - ox) / asp;
            d.y1 = ((cy - bh / 2) * isz - oy) / asp;
            d.x2 = ((cx + bw / 2) * isz - ox) / asp;
            d.y2 = ((cy + bh / 2) * isz - oy) / asp;
            for (int k = 0; k < 5; k++) {
                d.lm[k * 2]     = ((pr[0] + lnd[i * 10 + k * 2] * 0.1f * pr[2]) * isz - ox) / asp;
                d.lm[k * 2 + 1] = ((pr[1] + lnd[i * 10 + k * 2 + 1] * 0.1f * pr[3]) * isz - oy) / asp;
            }
            d.score = score;
            n_cand++;
        }
        int keep[256], n_keep = 0;
        nms_face(fd, n_cand, 0.4f, keep, &n_keep);
        out->text = "";
        for (int i = 0; i < n_keep; i++) {
            FaceDet& d = fd[keep[i]];
            int x1 = std::max(0, (int)d.x1), y1 = std::max(0, (int)d.y1);
            int x2 = std::min(sw - 1, (int)d.x2), y2 = std::min(sh - 1, (int)d.y2);
            if (want_jpeg) {
                draw_rect(src, sw, sh, x1, y1, x2, y2, 0, 255, 0, 3);
                for (int k = 0; k < 5; k++)
                    draw_point(src, sw, sh, (int)d.lm[k * 2], (int)d.lm[k * 2 + 1], 255, 40, 40, 3);
            }
            out->rects.push_back(d.x1 / sw); out->rects.push_back(d.y1 / sh);
            out->rects.push_back(d.x2 / sw); out->rects.push_back(d.y2 / sh);
            for (int k = 0; k < 5; k++) {
                out->points.push_back(d.lm[k * 2] / sw);
                out->points.push_back(d.lm[k * 2 + 1] / sh);
            }
            snprintf(line, sizeof(line), "face %.2f [%d,%d,%d,%d]", d.score, x1, y1, x2, y2);
            if (i == 0) out->text = line;
            else { out->text += "\n"; out->text += line; }
        }
        if (n_keep == 0) out->text = "no face detected";
    } else if (mode == VISION_MODE_HAND) {
        /* ---- MediaPipe two-stage: palm detect -> ROI -> 21 landmarks ---- */
        hand_init_anchors();
        int n_anchor = (int)(g_hand_anchors.size() / 4);
        const float* reg = optrs[0];    /* (2016,18) */
        const float* cls = optrs[1];    /* (2016,1) */
        float fx = (float)sw, fy = (float)sh;
        FaceDet pd[64];
        int n_cand = 0;
        for (int i = 0; i < n_anchor && n_cand < 64; i++) {
            float score = 1.0f / (1.0f + expf(-std::max(-100.0f, std::min(100.0f, cls[i]))));
            if (score < 0.5f) continue;
            const float* a = &g_hand_anchors[i * 4];
            float cx = (reg[i * 18 + 0] / isz + a[0]) * fx;
            float cy = (reg[i * 18 + 1] / isz + a[1]) * fy;
            float bw = (reg[i * 18 + 2] / isz) * fx;
            float bh = (reg[i * 18 + 3] / isz) * fy;
            FaceDet& d = pd[n_cand];
            d.x1 = cx - bw / 2; d.y1 = cy - bh / 2;
            d.x2 = cx + bw / 2; d.y2 = cy + bh / 2;
            d.score = score;
            for (int k = 0; k < 10; k++) d.lm[k] = 0;
            n_cand++;
        }
        int keep[64], n_keep = 0;
        nms_face(pd, n_cand, 0.3f, keep, &n_keep);
        OH_LOG_INFO(LOG_APP, "hand stage1: n_cand=%{public}d n_keep=%{public}d ctx2=%{public}p top1=%{public}.3f",
                    n_cand, n_keep, (void*)ctx2, n_cand > 0 ? pd[0].score : -1.0f);
        if (n_keep > 2) n_keep = 2; /* app v1: track at most two hands */
        out->text = "";
        for (int i = 0; i < n_keep; i++) {
            FaceDet& d = pd[keep[i]];
            int x1 = std::max(0, (int)d.x1), y1 = std::max(0, (int)d.y1);
            int x2 = std::min(sw - 1, (int)d.x2), y2 = std::min(sh - 1, (int)d.y2);
            if (want_jpeg) {
                draw_rect(src, sw, sh, x1, y1, x2, y2, 0, 255, 0, 2);
            }
            out->rects.push_back(d.x1 / sw); out->rects.push_back(d.y1 / sh);
            out->rects.push_back(d.x2 / sw); out->rects.push_back(d.y2 / sh);
            /* expand ROI and run landmark model */
            float cx = (d.x1 + d.x2) / 2, cy = (d.y1 + d.y2) / 2;
            float side = std::max(d.x2 - d.x1, d.y2 - d.y1) * 2.8f;
            int rx1 = std::max(0, (int)(cx - side / 2)), ry1 = std::max(0, (int)(cy - side / 2));
            int rx2 = std::min(sw, (int)(cx + side / 2)), ry2 = std::min(sh, (int)(cy + side / 2));
            if (rx2 - rx1 < 8 || ry2 - ry1 < 8 || !ctx2) {
                OH_LOG_WARN(LOG_APP, "hand roi skip: roi=[%{public}d,%{public}d,%{public}d,%{public}d] ctx2=%{public}p",
                            rx1, ry1, rx2, ry2, (void*)ctx2);
                continue;
            }
            unsigned char* crop = (unsigned char*)malloc((size_t)(rx2 - rx1) * (ry2 - ry1) * 3);
            for (int y = 0; y < ry2 - ry1; y++)
                memcpy(crop + (size_t)y * (rx2 - rx1) * 3,
                       src + (size_t)(ry1 + y) * sw * 3 + rx1 * 3, (size_t)(rx2 - rx1) * 3);
            unsigned char* lmk_in = (unsigned char*)malloc((size_t)HAND_LMK_SIZE * HAND_LMK_SIZE * 3);
            for (int y = 0; y < HAND_LMK_SIZE; y++) {
                int syy = y * (ry2 - ry1) / HAND_LMK_SIZE;
                for (int x = 0; x < HAND_LMK_SIZE; x++) {
                    int sxx = x * (rx2 - rx1) / HAND_LMK_SIZE;
                    memcpy(lmk_in + ((size_t)y * HAND_LMK_SIZE + x) * 3,
                           crop + ((size_t)syy * (rx2 - rx1) + sxx) * 3, 3);
                }
            }
            free(crop);
            rknn_input lin;
            memset(&lin, 0, sizeof(lin));
            lin.index = 0;
            lin.type = RKNN_TENSOR_UINT8;
            lin.fmt = RKNN_TENSOR_NHWC;
            lin.buf = lmk_in;
            lin.size = HAND_LMK_SIZE * HAND_LMK_SIZE * 3;
            int lrc = rknn_inputs_set(ctx2, 1, &lin);
            if (lrc == 0) lrc = rknn_run(ctx2, nullptr);
            OH_LOG_INFO(LOG_APP, "hand stage2: lrc=%{public}d", lrc);
            if (lrc == 0) {
                rknn_output louts[4];
                memset(louts, 0, sizeof(louts));
                int l_n = out_attrs2 ? (int)out_attrs2->size() : 4;
                for (int k = 0; k < l_n; k++) { louts[k].index = k; louts[k].want_float = 1; }
                if (rknn_outputs_get(ctx2, l_n, louts, nullptr) == 0) {
                    const float* co = (const float*)louts[0].buf; /* 63 = 21x3 */
                    float hscore = 1.0f / (1.0f + expf(-((const float*)louts[1].buf)[0]));
                    float handed = 1.0f / (1.0f + expf(-((const float*)louts[2].buf)[0]));
                    float rw = (float)(rx2 - rx1), rh = (float)(ry2 - ry1);
                    for (int j = 0; j < 21; j++) {
                        int px = (int)(rx1 + co[j * 3 + 0] / HAND_LMK_SIZE * rw);
                        int py = (int)(ry1 + co[j * 3 + 1] / HAND_LMK_SIZE * rh);
                        if (want_jpeg)
                            draw_point(src, sw, sh, px, py, 40, 90, 255, 3);
                        out->points.push_back((rx1 + co[j * 3 + 0] / HAND_LMK_SIZE * rw) / sw);
                        out->points.push_back((ry1 + co[j * 3 + 1] / HAND_LMK_SIZE * rh) / sh);
                    }
                    snprintf(line, sizeof(line), "hand%.0f%% %s 21pts",
                             hscore * 100, handed > 0.5f ? "Right" : "Left");
                    if (i == 0) out->text = line;
                    else { out->text += "\n"; out->text += line; }
                    rknn_outputs_release(ctx2, l_n, louts);
                }
            }
            free(lmk_in);
        }
        if (n_keep == 0) out->text = "no hand detected";
    } else if (mode == VISION_MODE_CLS) {
        int ncls = (int)(outs[0].size / sizeof(float));
        std::vector<float> logits((float*)outs[0].buf, (float*)outs[0].buf + ncls);
        for (int t = 0; t < 5 && t < ncls; t++) {
            int best = -1; float bv = -1e30f;
            for (int i = 0; i < ncls; i++) if (logits[i] > bv) { bv = logits[i]; best = i; }
            if (best < 0) break;
            logits[best] = -1e30f;
            const char* label = "";
            if (!g_synset.empty()) {
                int want = (ncls == 1001) ? best - 1 : best;
                if (want >= 0 && want < (int)g_synset.size()) label = g_synset[want].c_str();
            }
            snprintf(line, sizeof(line), "Top%d: #%d %.4f %s", t + 1, best, bv, label);
            if (t == 0) out->text = line;
            else { out->text += "\n"; out->text += line; }
        }
    } else if (mode == VISION_MODE_FIRE) {
        /* ---- 火焰检测（自训模型, model-zoo 风格导出）----
         * 输出布局: 每检测分支 2 张量: box[1,64,H,W] (偶数下标) +
         * cls[1,1,H,W] (奇数下标, 模型内已 sigmoid)。P2=4 分支(160/80/40/20),
         * 基线=3 分支(80/40/20)。取全部分支最大 cls 作为置信度。 */
        float best = 0; int best_idx = -1, bx = -1, by = -1;
        for (int i = 1; i < n_out; i += 2) {
            const rknn_tensor_attr& a = out_attrs[i];
            if (a.n_dims < 4) continue;
            int gh = a.dims[2], gw = a.dims[3];
            const float* f = optrs[i];
            for (int y = 0; y < gh; y++)
                for (int x = 0; x < gw; x++) {
                    float v = f[(size_t)y * gw + x];
                    if (v > best) { best = v; best_idx = i; bx = x; by = y; }
                }
        }
        if (best_idx < 0) {
            out->text = "fire: no cls outputs";
        } else {
            const rknn_tensor_attr& ca = out_attrs[best_idx];
            int gh = ca.dims[2], gw = ca.dims[3];
            int stride = IMG_SIZE / gh;
            /* DFL 解码取框（box 张量在前一个下标, [1,64,H,W]） */
            float d[4] = {1.5f, 1.5f, 1.5f, 1.5f};
            if (best_idx >= 1 && out_attrs[best_idx - 1].n_dims == 4 &&
                out_attrs[best_idx - 1].dims[1] == 64) {
                const rknn_tensor_attr& ba = out_attrs[best_idx - 1];
                int bh = ba.dims[2], bw = ba.dims[3];
                if (bh == gh && bw == gw) {
                    const float* box_t = optrs[best_idx - 1];
                    for (int g = 0; g < 4; g++) {
                        float sm[16], acc = 0;
                        for (int bin = 0; bin < 16; bin++)
                            sm[bin] = box_t[((g * 16 + bin) * gh + by) * gw + bx];
                        softmax16(sm, sm);
                        acc = 0;
                        for (int i2 = 0; i2 < 16; i2++) acc += sm[i2] * i2;
                        d[g] = acc;
                    }
                }
            }
            float fx1 = (bx + 0.5f - d[0]) * stride;
            float fy1 = (by + 0.5f - d[1]) * stride;
            float fx2 = (bx + 0.5f + d[2]) * stride;
            float fy2 = (by + 0.5f + d[3]) * stride;
            float scale; int pad_x, pad_y;
            get_letterbox_params(sw, sh, IMG_SIZE, &scale, &pad_x, &pad_y);
            int px1 = (int)((fx1 - pad_x) / scale), py1 = (int)((fy1 - pad_y) / scale);
            int px2 = (int)((fx2 - pad_x) / scale), py2 = (int)((fy2 - pad_y) / scale);
            if (px1 < 0) px1 = 0; if (py1 < 0) py1 = 0;
            if (px2 >= sw) px2 = sw - 1; if (py2 >= sh) py2 = sh - 1;
            /* ---- A+B: 迟滞双阈值 + EMA 平滑 + 框保持(500ms) ----
             * 实时模式: 新目标 conf>=0.15 建立跟踪; 已跟踪目标 conf>=0.08 即续命;
             * 短时丢失(<=500ms)沿用 EMA 平滑框; 超时才判定跟丢。照片模式用原逻辑。 */
            if (want_jpeg) {
                if (best >= 0.15f) {
                    draw_rect(src, sw, sh, px1, py1, px2, py2, 255, 60, 60, 3);
                    out->rects.push_back((float)px1 / sw);
                    out->rects.push_back((float)py1 / sh);
                    out->rects.push_back((float)px2 / sw);
                    out->rects.push_back((float)py2 / sh);
                }
                snprintf(line, sizeof(line), "conf=%.3f %s [%d,%d,%d,%d]",
                         best, best >= 0.15f ? "FIRE" : "clear", px1, py1, px2, py2);
                out->text = line;
            } else {
                static bool trk = false;
                static float ema[4] = {0, 0, 0, 0};
                static long last_seen = 0;
                long now = now_ms();
                float nx1 = (float)px1 / sw, ny1 = (float)py1 / sh;
                float nx2 = (float)px2 / sw, ny2 = (float)py2 / sh;
                bool draw = false;
                bool fire_now = false;
                if (best >= 0.15f) {
                    if (!trk) {
                        ema[0] = nx1; ema[1] = ny1; ema[2] = nx2; ema[3] = ny2;
                        trk = true;
                    } else {
                        const float a = 0.4f;
                        ema[0] += a * (nx1 - ema[0]);
                        ema[1] += a * (ny1 - ema[1]);
                        ema[2] += a * (nx2 - ema[2]);
                        ema[3] += a * (ny2 - ema[3]);
                    }
                    last_seen = now;
                    draw = true;
                    fire_now = true;
                } else if (trk && best >= 0.08f) {
                    /* 弱检出: 续命不更新框(弱框位置噪声大) */
                    last_seen = now;
                    draw = true;
                    fire_now = true;
                } else if (trk && now - last_seen <= 500) {
                    /* 保持: 沿用 EMA 框 */
                    draw = true;
                    fire_now = true;
                } else if (trk) {
                    trk = false;
                }
                if (trk && draw) {
                    int hx1 = (int)(ema[0] * sw), hy1 = (int)(ema[1] * sh);
                    int hx2 = (int)(ema[2] * sw), hy2 = (int)(ema[3] * sh);
                    if (hx1 < 0) hx1 = 0; if (hy1 < 0) hy1 = 0;
                    if (hx2 >= sw) hx2 = sw - 1; if (hy2 >= sh) hy2 = sh - 1;
                    if (!fire_now) {
                        draw_rect(src, sw, sh, hx1, hy1, hx2, hy2, 160, 160, 60, 2);
                    } else {
                        draw_rect(src, sw, sh, hx1, hy1, hx2, hy2, 255, 60, 60, 3);
                    }
                    out->rects.push_back((float)hx1 / sw);
                    out->rects.push_back((float)hy1 / sh);
                    out->rects.push_back((float)hx2 / sw);
                    out->rects.push_back((float)hy2 / sh);
                }
                snprintf(line, sizeof(line), "conf=%.3f %s %s",
                         best, fire_now ? "FIRE" : "clear",
                         (trk && !fire_now) ? "(hold)" : "");
                out->text = line;
            }
            OH_LOG_INFO(LOG_APP, "[FireVision] conf=%{public}.3f", best);
        }
    } else {
        Det dets[512];
        int n = detect_post_full(optrs, n_out, dets, 512, out_attrs, mode == VISION_MODE_SEG);

        float scale; int pad_x, pad_y;
        get_letterbox_params(sw, sh, IMG_SIZE, &scale, &pad_x, &pad_y);

        unsigned char* mask640 = nullptr;
        if (mode == VISION_MODE_SEG) {
            mask640 = (unsigned char*)malloc((size_t)IMG_SIZE * IMG_SIZE);
            float* proto = optrs[n_out - 1];
            int ph = out_attrs[n_out - 1].dims[2], pw = out_attrs[n_out - 1].dims[3];
            for (int i = 0; i < n; i++) {
                memset(mask640, 0, (size_t)IMG_SIZE * IMG_SIZE);
                for (int y = 0; y < IMG_SIZE; y++) {
                    for (int x = 0; x < IMG_SIZE; x++) {
                        int px = x * pw / IMG_SIZE, py = y * ph / IMG_SIZE;
                        if (px >= pw) px = pw - 1;
                        if (py >= ph) py = ph - 1;
                        float acc = 0;
                        for (int k = 0; k < 32; k++)
                            acc += g_segcoef[i].v[k] * proto[(k * ph + py) * pw + px];
                        float s = 1.0f / (1.0f + expf(-acc));
                        int in_box = x >= dets[i].x1 && x < dets[i].x2 && y >= dets[i].y1 && y < dets[i].y2;
                        mask640[y * IMG_SIZE + x] = (s > 0.5f && in_box) ? 255 : 0;
                    }
                }
                int r, g, b; class_color(dets[i].cls, &r, &g, &b);
                draw_mask_blend(src, sw, sh, mask640, r, g, b, scale, pad_x, pad_y);
            }
            free(mask640);
        }
        out->text = "";
        for (int i = 0; i < n; i++) {
            int x1 = (int)((dets[i].x1 - pad_x) / scale);
            int y1 = (int)((dets[i].y1 - pad_y) / scale);
            int x2 = (int)((dets[i].x2 - pad_x) / scale);
            int y2 = (int)((dets[i].y2 - pad_y) / scale);
            if (x1 < 0) x1 = 0; if (y1 < 0) y1 = 0;
            if (x2 >= sw) x2 = sw - 1; if (y2 >= sh) y2 = sh - 1;
            int r, g, b; class_color(dets[i].cls, &r, &g, &b);
            draw_rect(src, sw, sh, x1, y1, x2, y2, r, g, b, 3);
            const char* name = dets[i].cls < NUM_CLASSES ? COCO[dets[i].cls] : "?";
            snprintf(line, sizeof(line), "%s %.2f [%d,%d,%d,%d]", name, dets[i].score, x1, y1, x2, y2);
            if (i == 0) out->text = line;
            else { out->text += "\n"; out->text += line; }
        }
        if (n == 0) out->text = "no object detected";
    }
    rknn_outputs_release(ctx, n_out, outs.data());
    free(lb);

    /* encode annotated image to JPEG (photo mode only) */
    if (want_jpeg) {
        JpegMem jm; jm.buf = &out->jpeg;
        stbi_write_jpg_to_func(jpeg_write_cb, &jm, sw, sh, 3, src, 90);
    }

    out->elapsed_ms = now_ms() - t0;
    out->rc = 0;
    return 0;
}

/* ---------- public wrappers ---------- */
int vision_run(rknn_context ctx, const std::vector<rknn_tensor_attr>& in_attrs,
               const std::vector<rknn_tensor_attr>& out_attrs, int mode,
               const uint8_t* jpeg_data, size_t jpeg_len, VisionResult* out,
               rknn_context ctx2, const std::vector<rknn_tensor_attr>* in_attrs2,
               const std::vector<rknn_tensor_attr>* out_attrs2) {
    int sw, sh, ch;
    unsigned char* src = stbi_load_from_memory(jpeg_data, (int)jpeg_len, &sw, &sh, &ch, 3);
    if (!src) { out->rc = -10; out->text = "decode jpeg failed"; return out->rc; }
    int rc = run_pipeline(ctx, in_attrs, out_attrs, mode, src, sw, sh, true, out,
                          ctx2, in_attrs2, out_attrs2);
    stbi_image_free(src);
    return rc;
}

int vision_run_rgb(rknn_context ctx, const std::vector<rknn_tensor_attr>& in_attrs,
                   const std::vector<rknn_tensor_attr>& out_attrs, int mode,
                   const uint8_t* rgb, int width, int height, bool want_jpeg,
                   VisionResult* out,
                   rknn_context ctx2, const std::vector<rknn_tensor_attr>* in_attrs2,
                   const std::vector<rknn_tensor_attr>* out_attrs2) {
    return run_pipeline(ctx, in_attrs, out_attrs, mode, (unsigned char*)rgb,
                        width, height, want_jpeg, out, ctx2, in_attrs2, out_attrs2);
}

void nv21_to_rgb(const uint8_t* nv21, int width, int height, uint8_t* rgb) {
    const uint8_t* ypl = nv21;
    const uint8_t* upl = nv21 + (size_t)width * height; /* V,U interleaved */
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int yi = y * width + x;
            int ui = (y / 2) * width + (x & ~1); /* V at ui, U at ui+1 */
            int Y = ypl[yi] - 16;
            int V = upl[ui] - 128;
            int U = upl[ui + 1] - 128;
            int C = 298 * Y;
            int R = (C + 409 * V + 128) >> 8;
            int G = (C - 100 * U - 208 * V + 128) >> 8;
            int B = (C + 516 * U + 128) >> 8;
            rgb[yi * 3 + 0] = (uint8_t)(R < 0 ? 0 : R > 255 ? 255 : R);
            rgb[yi * 3 + 1] = (uint8_t)(G < 0 ? 0 : G > 255 ? 255 : G);
            rgb[yi * 3 + 2] = (uint8_t)(B < 0 ? 0 : B > 255 ? 255 : B);
        }
    }
}

/* RGBA8888 (OHOS camera ImageReceiver delivers RGBA) -> packed RGB888. */
void rgba_to_rgb(const uint8_t* rgba, int width, int height, uint8_t* rgb) {
    size_t npx = (size_t)width * height;
    for (size_t i = 0; i < npx; i++) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
}

/* YCBCR_422_SP (OHOS camera preview): Y plane then interleaved CbCr. */
void yuv422sp_to_rgb(const uint8_t* yuv, int width, int height, uint8_t* rgb) {
    const uint8_t* ypl = yuv;
    const uint8_t* cpl = yuv + (size_t)width * height; /* Cb,Cr interleaved */
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int yi = y * width + x;
            int ci = yi & ~1; /* Cb at ci, Cr at ci+1 (per 2 px horizontally) */
            int Y = ypl[yi] - 16;
            int U = cpl[ci] - 128;
            int V = cpl[ci + 1] - 128;
            int C = 298 * Y;
            int R = (C + 409 * V + 128) >> 8;
            int G = (C - 100 * U - 208 * V + 128) >> 8;
            int B = (C + 516 * U + 128) >> 8;
            rgb[yi * 3 + 0] = (uint8_t)(R < 0 ? 0 : R > 255 ? 255 : R);
            rgb[yi * 3 + 1] = (uint8_t)(G < 0 ? 0 : G > 255 ? 255 : G);
            rgb[yi * 3 + 2] = (uint8_t)(B < 0 ? 0 : B > 255 ? 255 : B);
        }
    }
}
