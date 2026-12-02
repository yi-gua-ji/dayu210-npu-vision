/*
 * RknnVision N-API binding: ohos-rknnrt bridge + vision pipeline.
 * Based on ohos-rknnrt-main/examples/deveco_hap/entry/src/main/cpp/rknn_napi.cpp
 * with added runVisionAsync (detect/seg/cls annotate+JPEG) and setSynset.
 */
#include <hilog/log.h>
#include <napi/native_api.h>

#include <chrono>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "ohos_rknnrt_bridge.h"
#include "rknn_api.h"
#include "vision_core.h"
#include "stb_image.h"
#include "stb_image_write.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x3200
#define LOG_TAG "RknnVisionNapi"

namespace {

struct ModelHolder {
    rknn_context ctx = 0;
    uint32_t n_input = 0;
    uint32_t n_output = 0;
    std::vector<rknn_tensor_attr> input_attrs;
    std::vector<rknn_tensor_attr> output_attrs;
};

std::mutex g_models_mu;
int64_t g_next_id = 1;
std::unordered_map<int64_t, std::shared_ptr<ModelHolder>> g_models;

std::string get_utf8_string(napi_env env, napi_value val) {
    size_t len = 0;
    if (napi_get_value_string_utf8(env, val, nullptr, 0, &len) != napi_ok) return {};
    std::string out(len, '\0');
    napi_get_value_string_utf8(env, val, out.data(), len + 1, &len);
    return out;
}

void set_prop_str(napi_env env, napi_value obj, const char* key, const std::string& val) {
    napi_value s;
    napi_create_string_utf8(env, val.c_str(), val.size(), &s);
    napi_set_named_property(env, obj, key, s);
}

void set_prop_i64(napi_env env, napi_value obj, const char* key, int64_t val) {
    napi_value n;
    napi_create_int64(env, val, &n);
    napi_set_named_property(env, obj, key, n);
}

void set_prop_double(napi_env env, napi_value obj, const char* key, double val) {
    napi_value n;
    napi_create_double(env, val, &n);
    napi_set_named_property(env, obj, key, n);
}

void set_prop_bool(napi_env env, napi_value obj, const char* key, bool val) {
    napi_value b;
    napi_get_boolean(env, val, &b);
    napi_set_named_property(env, obj, key, b);
}

std::shared_ptr<ModelHolder> populate_holder(rknn_context ctx, int core_mask) {
    if (core_mask >= 0) {
        (void)rknn_set_core_mask(ctx, static_cast<rknn_core_mask>(core_mask));
    }
    auto h = std::make_shared<ModelHolder>();
    h->ctx = ctx;
    rknn_input_output_num io{};
    if (rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io)) == RKNN_SUCC) {
        h->n_input = io.n_input;
        h->n_output = io.n_output;
    }
    h->input_attrs.resize(h->n_input);
    for (uint32_t i = 0; i < h->n_input; ++i) {
        std::memset(&h->input_attrs[i], 0, sizeof(rknn_tensor_attr));
        h->input_attrs[i].index = i;
        rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &h->input_attrs[i], sizeof(rknn_tensor_attr));
    }
    h->output_attrs.resize(h->n_output);
    for (uint32_t i = 0; i < h->n_output; ++i) {
        std::memset(&h->output_attrs[i], 0, sizeof(rknn_tensor_attr));
        h->output_attrs[i].index = i;
        rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &h->output_attrs[i], sizeof(rknn_tensor_attr));
    }
    return h;
}

napi_value NapiConfigure(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 1) {
        napi_valuetype t;
        napi_typeof(env, args[0], &t);
        if (t == napi_object) {
            const struct { const char* prop; const char* env_key; } map[] = {
                {"runtimeDir", "RKNN_OHOS_RUNTIME_DIR"},
                {"rknnLib", "RKNN_OHOS_LIB"},
                {"daemonSocket", "RKNN_OHOS_SOCKET"},
            };
            bool changed = false;
            for (const auto& item : map) {
                bool has = false;
                if (napi_has_named_property(env, args[0], item.prop, &has) == napi_ok && has) {
                    napi_value v;
                    napi_get_named_property(env, args[0], item.prop, &v);
                    napi_valuetype vt;
                    napi_typeof(env, v, &vt);
                    if (vt == napi_string) {
                        std::string s = get_utf8_string(env, v);
                        const char* cur = getenv(item.env_key);
                        std::string cur_s = cur ? cur : "";
                        if (s != cur_s) changed = true;
                        if (!s.empty()) setenv(item.env_key, s.c_str(), 1);
                        else unsetenv(item.env_key);
                    }
                }
            }
            /* Resetting the bridge tears down the ctrl connection; the daemon
             * forks a fresh worker per connection, which invalidates every
             * previously loaded context. Only reset when config actually changes. */
            if (changed) rknn_ohos_bridge_reset();
        }
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value NapiPing(napi_env env, napi_callback_info info) {
    (void)info;
    int32_t wpid = -1;
    int rc = rknn_ohos_bridge_ping(&wpid);
    ohos_rknn_bridge_info_t bi{};
    if (rc == RKNN_SUCC) rknn_ohos_bridge_get_info(&bi);

    napi_value obj;
    napi_create_object(env, &obj);
    set_prop_bool(env, obj, "ok", rc == RKNN_SUCC);
    set_prop_i64(env, obj, "workerPid", wpid);
    set_prop_bool(env, obj, "isDaemon", bi.is_daemon_mode != 0);
    set_prop_i64(env, obj, "activeContexts", bi.active_contexts);
    set_prop_i64(env, obj, "activeChannels", bi.active_channels);
    set_prop_str(env, obj, "rknnLib", bi.rknn_lib_path);
    return obj;
}

napi_value NapiLoadModel(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 1) {
        napi_throw_error(env, "EINVAL", "loadModel requires a file path string or ArrayBuffer");
        return nullptr;
    }
    int32_t core_mask = RKNN_NPU_CORE_AUTO;
    if (argc >= 2) {
        napi_valuetype ct;
        napi_typeof(env, args[1], &ct);
        if (ct == napi_number) napi_get_value_int32(env, args[1], &core_mask);
    }

    rknn_context ctx = 0;
    int rc = RKNN_ERR_PARAM_INVALID;
    bool is_ab = false;
    napi_is_arraybuffer(env, args[0], &is_ab);
    if (is_ab) {
        void* data = nullptr;
        size_t len = 0;
        napi_get_arraybuffer_info(env, args[0], &data, &len);
        OH_LOG_INFO(LOG_APP, "loadModel: ArrayBuffer len=%{public}zu", len);
        rc = rknn_init(&ctx, data, static_cast<uint32_t>(len), 0, nullptr);
    } else {
        std::string path = get_utf8_string(env, args[0]);
        OH_LOG_INFO(LOG_APP, "loadModel: path=%{public}s", path.c_str());
        rc = rknn_init(&ctx, const_cast<char*>(path.c_str()), 0, 0, nullptr);
    }
    OH_LOG_INFO(LOG_APP, "loadModel: rknn_init rc=%{public}d ctx=0x%{public}llx", rc, (unsigned long long)ctx);
    if (rc != RKNN_SUCC) {
        OH_LOG_ERROR(LOG_APP, "rknn_init failed rc=%{public}d", rc);
        napi_throw_error(env, "RKNN_INIT_FAIL", "rknn_init failed");
        return nullptr;
    }

    auto holder = populate_holder(ctx, core_mask);
    int64_t id = 0;
    {
        std::lock_guard<std::mutex> lk(g_models_mu);
        id = g_next_id++;
        g_models[id] = std::move(holder);
    }
    napi_value res;
    napi_create_int64(env, id, &res);
    return res;
}

napi_value NapiQueryInfo(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 1) return nullptr;
    int64_t id = 0;
    napi_get_value_int64(env, args[0], &id);

    std::shared_ptr<ModelHolder> h;
    {
        std::lock_guard<std::mutex> lk(g_models_mu);
        auto it = g_models.find(id);
        if (it != g_models.end()) h = it->second;
    }
    if (!h) {
        napi_throw_error(env, "ENOENT", "Invalid model handle");
        return nullptr;
    }

    rknn_sdk_version ver{};
    rknn_query(h->ctx, RKNN_QUERY_SDK_VERSION, &ver, sizeof(ver));

    napi_value obj;
    napi_create_object(env, &obj);
    set_prop_str(env, obj, "apiVersion", ver.api_version);
    set_prop_str(env, obj, "drvVersion", ver.drv_version);
    set_prop_i64(env, obj, "nInput", h->n_input);
    set_prop_i64(env, obj, "nOutput", h->n_output);
    return obj;
}

/* ---------- setSynset(ArrayBuffer): utf8 label lines ---------- */
napi_value NapiSetSynset(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    void* data = nullptr;
    size_t len = 0;
    bool is_ab = false;
    if (argc >= 1 && napi_is_arraybuffer(env, args[0], &is_ab) == napi_ok && is_ab) {
        napi_get_arraybuffer_info(env, args[0], &data, &len);
    }
    std::vector<std::string> labels;
    if (data && len) {
        const char* p = (const char*)data;
        size_t start = 0;
        for (size_t i = 0; i <= len; i++) {
            if (i == len || p[i] == '\n') {
                size_t e = i;
                if (e > start && p[e - 1] == '\r') e--;
                if (e > start) labels.push_back(std::string(p + start, e - start));
                start = i + 1;
            }
        }
    }
    vision_set_synset(labels);
    napi_value res;
    napi_create_int64(env, (int64_t)labels.size(), &res);
    return res;
}

/* ---------- runVisionAsync(handle, mode, jpegArrayBuffer[, handle2]) ---------- */
struct AsyncVisionWork {
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
    std::shared_ptr<ModelHolder> holder;
    std::shared_ptr<ModelHolder> holder2; /* hand landmark model (optional) */
    int mode = 0;
    std::vector<uint8_t> jpeg_in;
    VisionResult result;
};

void ExecuteVisionWork(napi_env env, void* data) {
    (void)env;
    auto* w = static_cast<AsyncVisionWork*>(data);
    OH_LOG_INFO(LOG_APP, "runVision: mode=%{public}d ctx=0x%{public}llx jpeg=%{public}zu bytes",
                w->mode, (unsigned long long)w->holder->ctx, w->jpeg_in.size());
    rknn_context ctx2 = w->holder2 ? w->holder2->ctx : 0;
    const std::vector<rknn_tensor_attr>* in2 = w->holder2 ? &w->holder2->input_attrs : nullptr;
    const std::vector<rknn_tensor_attr>* out2 = w->holder2 ? &w->holder2->output_attrs : nullptr;
    vision_run(w->holder->ctx, w->holder->input_attrs, w->holder->output_attrs,
               w->mode, w->jpeg_in.data(), w->jpeg_in.size(), &w->result,
               ctx2, in2, out2);
    OH_LOG_INFO(LOG_APP, "runVision: rc=%{public}d text=%{public}s", w->result.rc, w->result.text.c_str());
}

void CompleteVisionWork(napi_env env, napi_status status, void* data) {
    auto* w = static_cast<AsyncVisionWork*>(data);
    if (status != napi_ok || w->result.rc != 0) {
        napi_value err_msg, err;
        std::string s = "vision failed rc=" + std::to_string(w->result.rc);
        napi_create_string_utf8(env, s.c_str(), s.size(), &err_msg);
        napi_create_error(env, nullptr, err_msg, &err);
        napi_reject_deferred(env, w->deferred, err);
    } else {
        napi_value res_obj;
        napi_create_object(env, &res_obj);
        void* ab_ptr = nullptr;
        napi_value ab;
        napi_create_arraybuffer(env, w->result.jpeg.size(), &ab_ptr, &ab);
        if (!w->result.jpeg.empty()) memcpy(ab_ptr, w->result.jpeg.data(), w->result.jpeg.size());
        napi_set_named_property(env, res_obj, "jpeg", ab);
        set_prop_str(env, res_obj, "text", w->result.text);
        set_prop_double(env, res_obj, "elapsedMs", w->result.elapsed_ms);
        napi_resolve_deferred(env, w->deferred, res_obj);
    }
    napi_delete_async_work(env, w->work);
    delete w;
}

napi_value NapiRunVisionAsync(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value args[4];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 3) {
        napi_throw_error(env, "EINVAL", "runVisionAsync(handle, mode, jpegBuffer[, handle2])");
        return nullptr;
    }
    int64_t id = 0;
    napi_get_value_int64(env, args[0], &id);
    int32_t mode = 0;
    napi_get_value_int32(env, args[1], &mode);

    void* in_ptr = nullptr;
    size_t in_len = 0;
    bool is_ab = false;
    if (napi_is_arraybuffer(env, args[2], &is_ab) != napi_ok || !is_ab) {
        napi_throw_error(env, "EINVAL", "Third argument must be ArrayBuffer (jpeg bytes)");
        return nullptr;
    }
    napi_get_arraybuffer_info(env, args[2], &in_ptr, &in_len);

    std::shared_ptr<ModelHolder> holder;
    std::shared_ptr<ModelHolder> holder2;
    {
        std::lock_guard<std::mutex> lk(g_models_mu);
        auto it = g_models.find(id);
        if (it != g_models.end()) holder = it->second;
        if (argc >= 4) {
            int64_t id2 = 0;
            if (napi_get_value_int64(env, args[3], &id2) == napi_ok) {
                auto it2 = g_models.find(id2);
                if (it2 != g_models.end()) holder2 = it2->second;
            }
        }
    }
    if (!holder) {
        napi_throw_error(env, "ENOENT", "Invalid model handle");
        return nullptr;
    }

    auto* work = new AsyncVisionWork();
    work->holder = std::move(holder);
    work->holder2 = std::move(holder2);
    work->mode = mode;
    work->jpeg_in.assign(static_cast<const uint8_t*>(in_ptr),
                         static_cast<const uint8_t*>(in_ptr) + in_len);

    napi_value promise;
    napi_create_promise(env, &work->deferred, &promise);
    napi_value name;
    napi_create_string_utf8(env, "rknn_vision_async", NAPI_AUTO_LENGTH, &name);
    napi_create_async_work(env, nullptr, name, ExecuteVisionWork, CompleteVisionWork, work, &work->work);
    napi_queue_async_work(env, work->work);
    return promise;
}

/* ---------- runFrameAsync(handle, mode, nv21ArrayBuffer, w, h[, handle2]) ----------
 * Camera real-time mode: NV21 frame in, normalized rects/points out (no JPEG). */
struct AsyncFrameWork {
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
    std::shared_ptr<ModelHolder> holder;
    std::shared_ptr<ModelHolder> holder2;
    int mode = 0;
    int w = 0;
    int h = 0;
    std::vector<uint8_t> nv21;
    VisionResult result;
};

void ExecuteFrameWork(napi_env env, void* data) {
    (void)env;
    auto* w = static_cast<AsyncFrameWork*>(data);
    rknn_context ctx2 = w->holder2 ? w->holder2->ctx : 0;
    const std::vector<rknn_tensor_attr>* in2 = w->holder2 ? &w->holder2->input_attrs : nullptr;
    const std::vector<rknn_tensor_attr>* out2 = w->holder2 ? &w->holder2->output_attrs : nullptr;
    uint8_t* rgb = (uint8_t*)malloc((size_t)w->w * w->h * 3);
    if (!rgb) {
        w->result.rc = -11;
        w->result.text = "alloc rgb failed";
        return;
    }
    if (w->nv21.size() >= (size_t)w->w * w->h * 4) {
        rgba_to_rgb(w->nv21.data(), w->w, w->h, rgb);     /* ImageReceiver delivers RGBA */
    } else if (w->nv21.size() >= (size_t)w->w * w->h * 2) {
        yuv422sp_to_rgb(w->nv21.data(), w->w, w->h, rgb); /* 422SP = Y + UV plane */
    } else {
        nv21_to_rgb(w->nv21.data(), w->w, w->h, rgb);     /* NV21 = Y + VU plane */
    }
    vision_run_rgb(w->holder->ctx, w->holder->input_attrs, w->holder->output_attrs,
                   w->mode, rgb, w->w, w->h, false, &w->result, ctx2, in2, out2);
    free(rgb);
    OH_LOG_INFO(LOG_APP, "runFrame: mode=%{public}d rc=%{public}d %{public}s (%{public}.0f ms)",
                w->mode, w->result.rc, w->result.text.c_str(), w->result.elapsed_ms);
}

void CompleteFrameWork(napi_env env, napi_status status, void* data) {
    auto* w = static_cast<AsyncFrameWork*>(data);
    if (status != napi_ok || w->result.rc != 0) {
        napi_value err_msg, err;
        std::string s = "frame failed rc=" + std::to_string(w->result.rc);
        napi_create_string_utf8(env, s.c_str(), s.size(), &err_msg);
        napi_create_error(env, nullptr, err_msg, &err);
        napi_reject_deferred(env, w->deferred, err);
    } else {
        napi_value res, arr;
        napi_create_object(env, &res);
        napi_create_array_with_length(env, w->result.rects.size(), &arr);
        for (size_t i = 0; i < w->result.rects.size(); i++) {
            napi_value v;
            napi_create_double(env, w->result.rects[i], &v);
            napi_set_element(env, arr, (uint32_t)i, v);
        }
        napi_set_named_property(env, res, "rects", arr);
        napi_create_array_with_length(env, w->result.points.size(), &arr);
        for (size_t i = 0; i < w->result.points.size(); i++) {
            napi_value v;
            napi_create_double(env, w->result.points[i], &v);
            napi_set_element(env, arr, (uint32_t)i, v);
        }
        napi_set_named_property(env, res, "points", arr);
        set_prop_str(env, res, "text", w->result.text);
        set_prop_double(env, res, "elapsedMs", w->result.elapsed_ms);
        napi_resolve_deferred(env, w->deferred, res);
    }
    napi_delete_async_work(env, w->work);
    delete w;
}

napi_value NapiRunFrameAsync(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value args[6];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 5) {
        napi_throw_error(env, "EINVAL", "runFrameAsync(handle, mode, nv21, w, h[, handle2])");
        return nullptr;
    }
    auto* w = new AsyncFrameWork();
    napi_get_value_int32(env, args[1], &w->mode);
    napi_get_value_int32(env, args[3], &w->w);
    napi_get_value_int32(env, args[4], &w->h);

    void* in_ptr = nullptr;
    size_t in_len = 0;
    bool is_ab = false;
    if (napi_is_arraybuffer(env, args[2], &is_ab) != napi_ok || !is_ab) {
        napi_throw_error(env, "EINVAL", "Third argument must be ArrayBuffer (nv21 frame)");
        delete w;
        return nullptr;
    }
    napi_get_arraybuffer_info(env, args[2], &in_ptr, &in_len);
    w->nv21.assign(static_cast<const uint8_t*>(in_ptr), static_cast<const uint8_t*>(in_ptr) + in_len);

    {
        std::lock_guard<std::mutex> lk(g_models_mu);
        int64_t id = 0;
        napi_get_value_int64(env, args[0], &id);
        auto it = g_models.find(id);
        if (it != g_models.end()) w->holder = it->second;
        if (argc >= 6) {
            int64_t id2 = 0;
            if (napi_get_value_int64(env, args[5], &id2) == napi_ok) {
                auto it2 = g_models.find(id2);
                if (it2 != g_models.end()) w->holder2 = it2->second;
            }
        }
    }
    if (!w->holder) {
        napi_throw_error(env, "ENOENT", "Invalid model handle");
        delete w;
        return nullptr;
    }

    napi_value promise;
    napi_create_promise(env, &w->deferred, &promise);
    napi_value name;
    napi_create_string_utf8(env, "rknn_frame_async", NAPI_AUTO_LENGTH, &name);
    napi_create_async_work(env, nullptr, name, ExecuteFrameWork, CompleteFrameWork, w, &w->work);
    napi_queue_async_work(env, w->work);
    return promise;
}

napi_value NapiReleaseModel(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value args[1];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc >= 1) {
        int64_t id = 0;
        napi_get_value_int64(env, args[0], &id);
        std::shared_ptr<ModelHolder> h;
        {
            std::lock_guard<std::mutex> lk(g_models_mu);
            auto it = g_models.find(id);
            if (it != g_models.end()) {
                h = std::move(it->second);
                g_models.erase(it);
            }
        }
        if (h && h->ctx) rknn_destroy(h->ctx);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        {"configure", nullptr, NapiConfigure, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"ping", nullptr, NapiPing, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"loadModel", nullptr, NapiLoadModel, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"queryInfo", nullptr, NapiQueryInfo, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSynset", nullptr, NapiSetSynset, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runVisionAsync", nullptr, NapiRunVisionAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runFrameAsync", nullptr, NapiRunFrameAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"releaseModel", nullptr, NapiReleaseModel, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    return exports;
}

napi_module g_module = {
    1,
    0,
    nullptr,
    Init,
    "ohos_rknn_napi",
    nullptr,
    {0},
};

}  // namespace

extern "C" __attribute__((constructor)) void RegisterOhosRknnNapiModule(void) {
    napi_module_register(&g_module);
}
