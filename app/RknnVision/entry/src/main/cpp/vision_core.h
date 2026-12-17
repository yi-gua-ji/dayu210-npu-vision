/*
 * vision_core: inference + postprocess + drawing + JPEG encode for the
 * RknnVision on-board app. Ported from demo.c (NCHW decode, verified
 * against PC simulator).
 *
 * Input : JPEG bytes (from ArkTS ImagePacker), a loaded rknn_context and
 *         its tensor attrs, and a mode (0=detect 1=seg 2=cls).
 * Output: JPEG bytes of the annotated image + human-readable result text.
 */
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "rknn_api.h"

#define VISION_MODE_DETECT 0
#define VISION_MODE_SEG 1
#define VISION_MODE_CLS 2
#define VISION_MODE_FACE 3   /* RetinaFace: detect + 5 landmarks (single ctx) */
#define VISION_MODE_HAND 4   /* MediaPipe two-stage: palm det + 21 kpts (ctx + ctx2) */
#define VISION_MODE_FIRE 5   /* 火焰检测: fire_p2.rknn (model-zoo mz 导出, 8 输出 P2 / 6 输出基线) */

struct VisionResult {
    int rc = 0;                  // 0 ok, negative on failure
    double elapsed_ms = 0.0;
    std::string text;            // newline-separated result lines for the UI
    std::vector<uint8_t> jpeg;   // annotated JPEG (photo mode; empty in frame mode)
    /* real-time overlay results, normalized 0..1 (frame mode) */
    std::vector<float> rects;    // x,y,x2,y2 per instance (face box / palm ROI)
    std::vector<float> points;   // x,y per keypoint (5 per face / 21 per hand)
};

void vision_set_synset(const std::vector<std::string>& labels);

/* Runs one inference. rknn_ctx must be initialized (memfd model is fine).
 * in_attrs/out_attrs must be the queried attrs of that context.
 * For VISION_MODE_HAND, ctx2/attrs2 must be the loaded landmark model. */
int vision_run(rknn_context ctx, const std::vector<rknn_tensor_attr>& in_attrs,
               const std::vector<rknn_tensor_attr>& out_attrs, int mode,
               const uint8_t* jpeg_data, size_t jpeg_len, VisionResult* out,
               rknn_context ctx2 = 0,
               const std::vector<rknn_tensor_attr>* in_attrs2 = nullptr,
               const std::vector<rknn_tensor_attr>* out_attrs2 = nullptr);

/* Same pipeline starting from a packed-RGB frame (camera real-time mode).
 * want_jpeg=false skips drawing/JPEG encode and fills rects/points instead. */
int vision_run_rgb(rknn_context ctx, const std::vector<rknn_tensor_attr>& in_attrs,
                   const std::vector<rknn_tensor_attr>& out_attrs, int mode,
                   const uint8_t* rgb, int width, int height, bool want_jpeg,
                   VisionResult* out,
                   rknn_context ctx2 = 0,
                   const std::vector<rknn_tensor_attr>* in_attrs2 = nullptr,
                   const std::vector<rknn_tensor_attr>* out_attrs2 = nullptr);

/* NV21 (Y plane then interleaved VU) -> packed RGB888. */
void nv21_to_rgb(const uint8_t* nv21, int width, int height, uint8_t* rgb);

/* YCBCR_422_SP (OHOS camera preview format) -> packed RGB888. */
void yuv422sp_to_rgb(const uint8_t* yuv, int width, int height, uint8_t* rgb);

/* RGBA8888 -> packed RGB888. */
void rgba_to_rgb(const uint8_t* rgba, int width, int height, uint8_t* rgb);
