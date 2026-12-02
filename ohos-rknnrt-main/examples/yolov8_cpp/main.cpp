/*
 * Multi-core 3-thread YOLOv8 RKNN C++17 example for OpenHarmony (ohos-rknnrt).
 *
 * Demonstrates:
 *  - Standard unmodified rknn_api.h usage (zero ohos-specific API calls required)
 *  - Weight-shared 3-core NPU worker pool via rknn_dup_context() (RK3588 CORE_0/1/2)
 *  - Dependency-free letterbox preprocessing + YOLOv8 DFL/NMS postprocessing
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

#include "rknn_api.h"

namespace {

struct Detection {
    float x1, y1, x2, y2;
    float score;
    int   cls_id;
};

struct LetterboxMeta {
    float scale;
    int   pad_x;
    int   pad_y;
};

LetterboxMeta letterbox_rgb(const uint8_t* src, int sw, int sh,
                            uint8_t* dst, int dw, int dh) {
    float scale = std::min(static_cast<float>(dw) / sw, static_cast<float>(dh) / sh);
    int nw = static_cast<int>(std::round(sw * scale));
    int nh = static_cast<int>(std::round(sh * scale));
    int px = (dw - nw) / 2;
    int py = (dh - nh) / 2;
    std::memset(dst, 114, static_cast<size_t>(dw) * dh * 3);
    for (int y = 0; y < nh; ++y) {
        int sy = std::min(sh - 1, static_cast<int>(y / scale));
        for (int x = 0; x < nw; ++x) {
            int sx = std::min(sw - 1, static_cast<int>(x / scale));
            const uint8_t* sp = src + (sy * sw + sx) * 3;
            uint8_t* dp = dst + ((y + py) * dw + (x + px)) * 3;
            dp[0] = sp[0];
            dp[1] = sp[1];
            dp[2] = sp[2];
        }
    }
    return {scale, px, py};
}

float iou(const Detection& a, const Detection& b) {
    float xx1 = std::max(a.x1, b.x1);
    float yy1 = std::max(a.y1, b.y1);
    float xx2 = std::min(a.x2, b.x2);
    float yy2 = std::min(a.y2, b.y2);
    float w = std::max(0.0f, xx2 - xx1);
    float h = std::max(0.0f, yy2 - yy1);
    float inter = w * h;
    float area_a = std::max(0.0f, a.x2 - a.x1) * std::max(0.0f, a.y2 - a.y1);
    float area_b = std::max(0.0f, b.x2 - b.x1) * std::max(0.0f, b.y2 - b.y1);
    return inter / (area_a + area_b - inter + 1e-6f);
}

std::vector<Detection> nms(std::vector<Detection> dets, float iou_thr) {
    std::sort(dets.begin(), dets.end(),
              [](const Detection& a, const Detection& b) { return a.score > b.score; });
    std::vector<Detection> keep;
    std::vector<uint8_t> suppressed(dets.size(), 0);
    for (size_t i = 0; i < dets.size(); ++i) {
        if (suppressed[i]) continue;
        keep.push_back(dets[i]);
        for (size_t j = i + 1; j < dets.size(); ++j) {
            if (!suppressed[j] && dets[i].cls_id == dets[j].cls_id &&
                iou(dets[i], dets[j]) > iou_thr) {
                suppressed[j] = 1;
            }
        }
    }
    return keep;
}

float dfl_expectation(const float* logits, int dfl_len) {
    float max_v = logits[0];
    for (int i = 1; i < dfl_len; ++i) max_v = std::max(max_v, logits[i]);
    float sum = 0.0f, acc = 0.0f;
    for (int i = 0; i < dfl_len; ++i) {
        float e = std::exp(logits[i] - max_v);
        sum += e;
        acc += e * static_cast<float>(i);
    }
    return acc / (sum + 1e-9f);
}

/* Standard Rockchip rknn_model_zoo YOLOv8 3-branch (box, cls, score_sum) or 2-branch decoder */
std::vector<Detection> decode_yolov8_outputs(const std::vector<std::vector<float>>& outs,
                                             const std::vector<rknn_tensor_attr>& attrs,
                                             int model_w, int model_h,
                                             const LetterboxMeta& lb,
                                             float conf_thr, float nms_thr) {
    std::vector<Detection> dets;
    const size_t n_out = outs.size();
    const size_t pair_per_branch = (n_out == 9) ? 3 : ((n_out == 6) ? 2 : 0);
    if (pair_per_branch == 0) return dets;

    for (size_t b = 0; b < 3; ++b) {
        const auto& box_attr = attrs[b * pair_per_branch + 0];
        const auto& cls_attr = attrs[b * pair_per_branch + 1];
        const auto& box_data = outs[b * pair_per_branch + 0];
        const auto& cls_data = outs[b * pair_per_branch + 1];

        int grid_h = static_cast<int>(box_attr.dims[2]);
        int grid_w = static_cast<int>(box_attr.dims[3]);
        int dfl_len = static_cast<int>(box_attr.dims[1]) / 4;
        int n_cls = static_cast<int>(cls_attr.dims[1]);
        if (grid_h <= 0 || grid_w <= 0 || dfl_len <= 0 || n_cls <= 0) continue;

        float stride_x = static_cast<float>(model_w) / grid_w;
        float stride_y = static_cast<float>(model_h) / grid_h;
        size_t grid_len = static_cast<size_t>(grid_h) * grid_w;

        for (int y = 0; y < grid_h; ++y) {
            for (int x = 0; x < grid_w; ++x) {
                size_t cell = static_cast<size_t>(y) * grid_w + x;
                int best_c = -1;
                float best_s = conf_thr;
                for (int c = 0; c < n_cls; ++c) {
                    float s = cls_data[static_cast<size_t>(c) * grid_len + cell];
                    if (s > best_s) {
                        best_s = s;
                        best_c = c;
                    }
                }
                if (best_c < 0) continue;

                float dist[4];
                std::vector<float> tmp(static_cast<size_t>(dfl_len));
                for (int side = 0; side < 4; ++side) {
                    for (int k = 0; k < dfl_len; ++k) {
                        tmp[static_cast<size_t>(k)] =
                            box_data[static_cast<size_t>(side * dfl_len + k) * grid_len + cell];
                    }
                    dist[side] = dfl_expectation(tmp.data(), dfl_len);
                }
                float cx = static_cast<float>(x) + 0.5f;
                float cy = static_cast<float>(y) + 0.5f;
                float x1 = ((cx - dist[0]) * stride_x - lb.pad_x) / lb.scale;
                float y1 = ((cy - dist[1]) * stride_y - lb.pad_y) / lb.scale;
                float x2 = ((cx + dist[2]) * stride_x - lb.pad_x) / lb.scale;
                float y2 = ((cy + dist[3]) * stride_y - lb.pad_y) / lb.scale;
                dets.push_back({x1, y1, x2, y2, best_s, best_c});
            }
        }
    }
    return nms(std::move(dets), nms_thr);
}

std::vector<uint8_t> read_file(const char* path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    auto sz = f.tellg();
    if (sz <= 0) return {};
    f.seekg(0);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    f.read(reinterpret_cast<char*>(buf.data()), sz);
    return buf;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::cerr << "Usage: " << argv[0]
                  << " <yolov8.rknn> <image.rgb> <width> <height> [threads=3] [iters_per_thread=30]\n";
        return 1;
    }
    const char* model_path = argv[1];
    const char* rgb_path = argv[2];
    int img_w = std::atoi(argv[3]);
    int img_h = std::atoi(argv[4]);
    int n_threads = (argc > 5) ? std::max(1, std::min(3, std::atoi(argv[5]))) : 3;
    int iters = (argc > 6) ? std::max(1, std::atoi(argv[6])) : 30;

    auto model_bytes = read_file(model_path);
    auto raw_rgb = read_file(rgb_path);
    if (model_bytes.empty() || raw_rgb.size() < static_cast<size_t>(img_w) * img_h * 3) {
        std::cerr << "Failed to load model or raw RGB image\n";
        return 2;
    }

    const rknn_core_mask masks[3] = {RKNN_NPU_CORE_0, RKNN_NPU_CORE_1, RKNN_NPU_CORE_2};
    std::vector<rknn_context> ctxs(static_cast<size_t>(n_threads), 0);
    if (rknn_init(&ctxs[0], model_bytes.data(), static_cast<uint32_t>(model_bytes.size()), 0, nullptr) != RKNN_SUCC) {
        std::cerr << "rknn_init failed\n";
        return 3;
    }
    rknn_set_core_mask(ctxs[0], masks[0]);
    for (int i = 1; i < n_threads; ++i) {
        if (rknn_dup_context(&ctxs[0], &ctxs[static_cast<size_t>(i)]) != RKNN_SUCC) {
            std::cerr << "rknn_dup_context failed for thread " << i << "\n";
            return 4;
        }
        rknn_set_core_mask(ctxs[static_cast<size_t>(i)], masks[i]);
    }

    rknn_input_output_num io{};
    rknn_query(ctxs[0], RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io));
    rknn_tensor_attr in_attr{};
    in_attr.index = 0;
    rknn_query(ctxs[0], RKNN_QUERY_INPUT_ATTR, &in_attr, sizeof(in_attr));
    int model_h = static_cast<int>(in_attr.dims[1]);
    int model_w = static_cast<int>(in_attr.dims[2]);

    std::vector<rknn_tensor_attr> out_attrs(io.n_output);
    for (uint32_t i = 0; i < io.n_output; ++i) {
        std::memset(&out_attrs[i], 0, sizeof(rknn_tensor_attr));
        out_attrs[i].index = i;
        rknn_query(ctxs[0], RKNN_QUERY_OUTPUT_ATTR, &out_attrs[i], sizeof(rknn_tensor_attr));
    }

    std::vector<uint8_t> lb_rgb(static_cast<size_t>(model_w) * model_h * 3);
    LetterboxMeta lb = letterbox_rgb(raw_rgb.data(), img_w, img_h, lb_rgb.data(), model_w, model_h);

    std::atomic<int> failures{0};
    std::vector<Detection> sample_dets;
    auto t0 = std::chrono::steady_clock::now();

    std::vector<std::thread> pool;
    for (int t = 0; t < n_threads; ++t) {
        pool.emplace_back([&, t]() {
            rknn_context ctx = ctxs[static_cast<size_t>(t)];
            rknn_input inp{};
            inp.index = 0;
            inp.type = RKNN_TENSOR_UINT8;
            inp.fmt = RKNN_TENSOR_NHWC;
            inp.buf = lb_rgb.data();
            inp.size = static_cast<uint32_t>(lb_rgb.size());

            std::vector<rknn_output> outs(io.n_output);
            for (int it = 0; it < iters; ++it) {
                std::memset(outs.data(), 0, sizeof(rknn_output) * io.n_output);
                for (uint32_t i = 0; i < io.n_output; ++i) {
                    outs[i].index = i;
                    outs[i].want_float = 1;
                    outs[i].is_prealloc = 0;
                }
                if (rknn_inputs_set(ctx, 1, &inp) != RKNN_SUCC ||
                    rknn_run(ctx, nullptr) != RKNN_SUCC ||
                    rknn_outputs_get(ctx, io.n_output, outs.data(), nullptr) != RKNN_SUCC) {
                    failures.fetch_add(1);
                    break;
                }
                if (t == 0 && it == iters - 1) {
                    std::vector<std::vector<float>> fouts(io.n_output);
                    for (uint32_t i = 0; i < io.n_output; ++i) {
                        size_t cnt = outs[i].size / sizeof(float);
                        fouts[i].resize(cnt);
                        if (cnt > 0 && outs[i].buf) {
                            std::memcpy(fouts[i].data(), outs[i].buf, cnt * sizeof(float));
                        }
                    }
                    sample_dets = decode_yolov8_outputs(fouts, out_attrs, model_w, model_h, lb, 0.25f, 0.45f);
                }
                rknn_outputs_release(ctx, io.n_output, outs.data());
            }
        });
    }
    for (auto& th : pool) th.join();

    double wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    int total = n_threads * iters;
    std::printf("YOLOv8 %d-core pool (%d frames): wall=%.1f ms, throughput=%.1f FPS, detections=%zu, failures=%d\n",
                n_threads, total, wall_ms, total * 1000.0 / wall_ms, sample_dets.size(), failures.load());
    for (size_t i = 0; i < std::min<size_t>(sample_dets.size(), 10); ++i) {
        const auto& d = sample_dets[i];
        std::printf("  det[%zu]: cls=%d score=%.3f box=[%.1f, %.1f, %.1f, %.1f]\n",
                    i, d.cls_id, d.score, d.x1, d.y1, d.x2, d.y2);
    }

    for (auto c : ctxs) rknn_destroy(c);
    return failures.load() == 0 ? 0 : 5;
}
