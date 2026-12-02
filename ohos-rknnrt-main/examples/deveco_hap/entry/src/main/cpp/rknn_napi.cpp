/*
 * OpenHarmony API 12 N-API C++ binding for ohos-rknnrt.
 *
 * Exposes non-blocking async RKNN NPU inference (including multi-core
 * rknn_dup_context parallel execution) directly to ArkTS.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <hilog/log.h>
#include <napi/native_api.h>

#include <chrono>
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

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x3200
#define LOG_TAG "OhosRknnNapi"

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
            for (const auto& item : map) {
                bool has = false;
                if (napi_has_named_property(env, args[0], item.prop, &has) == napi_ok && has) {
                    napi_value v;
                    napi_get_named_property(env, args[0], item.prop, &v);
                    napi_valuetype vt;
                    napi_typeof(env, v, &vt);
                    if (vt == napi_string) {
                        std::string s = get_utf8_string(env, v);
                        if (!s.empty()) setenv(item.env_key, s.c_str(), 1);
                        else unsetenv(item.env_key);
                    }
                }
            }
        }
    }
    rknn_ohos_bridge_reset();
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
        rc = rknn_init(&ctx, data, static_cast<uint32_t>(len), 0, nullptr);
    } else {
        std::string path = get_utf8_string(env, args[0]);
        rc = rknn_init(&ctx, const_cast<char*>(path.c_str()), 0, 0, nullptr);
    }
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

napi_value NapiDupContext(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 1) {
        napi_throw_error(env, "EINVAL", "dupContext requires source model handle");
        return nullptr;
    }
    int64_t src_id = 0;
    napi_get_value_int64(env, args[0], &src_id);
    int32_t core_mask = RKNN_NPU_CORE_AUTO;
    if (argc >= 2) napi_get_value_int32(env, args[1], &core_mask);

    std::shared_ptr<ModelHolder> src;
    {
        std::lock_guard<std::mutex> lk(g_models_mu);
        auto it = g_models.find(src_id);
        if (it != g_models.end()) src = it->second;
    }
    if (!src) {
        napi_throw_error(env, "ENOENT", "Invalid model handle");
        return nullptr;
    }

    rknn_context out_ctx = 0;
    int rc = rknn_dup_context(&src->ctx, &out_ctx);
    if (rc != RKNN_SUCC) {
        napi_throw_error(env, "RKNN_DUP_FAIL", "rknn_dup_context failed");
        return nullptr;
    }
    auto holder = populate_holder(out_ctx, core_mask);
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

struct AsyncRunWork {
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
    std::shared_ptr<ModelHolder> holder;
    std::vector<uint8_t> input_bytes;
    std::vector<std::vector<float>> outputs;
    double elapsed_ms = 0.0;
    int rc = RKNN_ERR_FAIL;
};

void ExecuteRunWork(napi_env env, void* data) {
    (void)env;
    auto* w = static_cast<AsyncRunWork*>(data);
    auto t0 = std::chrono::steady_clock::now();

    rknn_input inp{};
    inp.index = 0;
    inp.type = RKNN_TENSOR_UINT8;
    inp.fmt = RKNN_TENSOR_NHWC;
    inp.pass_through = 0;
    inp.buf = w->input_bytes.data();
    inp.size = static_cast<uint32_t>(w->input_bytes.size());

    int rc = rknn_inputs_set(w->holder->ctx, 1, &inp);
    if (rc == RKNN_SUCC) rc = rknn_run(w->holder->ctx, nullptr);
    if (rc == RKNN_SUCC) {
        const uint32_t n_out = w->holder->n_output;
        std::vector<rknn_output> outs(n_out);
        std::memset(outs.data(), 0, sizeof(rknn_output) * n_out);
        for (uint32_t i = 0; i < n_out; ++i) {
            outs[i].index = i;
            outs[i].want_float = 1;
            outs[i].is_prealloc = 0;
        }
        rc = rknn_outputs_get(w->holder->ctx, n_out, outs.data(), nullptr);
        if (rc == RKNN_SUCC) {
            w->outputs.resize(n_out);
            for (uint32_t i = 0; i < n_out; ++i) {
                size_t cnt = outs[i].size / sizeof(float);
                w->outputs[i].resize(cnt);
                if (cnt > 0 && outs[i].buf) {
                    std::memcpy(w->outputs[i].data(), outs[i].buf, cnt * sizeof(float));
                }
            }
            rknn_outputs_release(w->holder->ctx, n_out, outs.data());
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    w->elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    w->rc = rc;
}

void CompleteRunWork(napi_env env, napi_status status, void* data) {
    auto* w = static_cast<AsyncRunWork*>(data);
    if (status != napi_ok || w->rc != RKNN_SUCC) {
        napi_value err_msg, err;
        std::string s = "RKNN inference failed rc=" + std::to_string(w->rc);
        napi_create_string_utf8(env, s.c_str(), s.size(), &err_msg);
        napi_create_error(env, nullptr, err_msg, &err);
        napi_reject_deferred(env, w->deferred, err);
    } else {
        napi_value res_obj, out_arr;
        napi_create_object(env, &res_obj);
        napi_create_array_with_length(env, w->outputs.size(), &out_arr);
        for (size_t i = 0; i < w->outputs.size(); ++i) {
            size_t bytes = w->outputs[i].size() * sizeof(float);
            void* ab_ptr = nullptr;
            napi_value ab, f32;
            napi_create_arraybuffer(env, bytes, &ab_ptr, &ab);
            if (bytes > 0) std::memcpy(ab_ptr, w->outputs[i].data(), bytes);
            napi_create_typedarray(env, napi_float32_array, w->outputs[i].size(), ab, 0, &f32);
            napi_set_element(env, out_arr, static_cast<uint32_t>(i), f32);
        }
        napi_set_named_property(env, res_obj, "outputs", out_arr);
        set_prop_double(env, res_obj, "elapsedMs", w->elapsed_ms);
        napi_resolve_deferred(env, w->deferred, res_obj);
    }
    napi_delete_async_work(env, w->work);
    delete w;
}

napi_value NapiRunUint8Async(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2];
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 2) {
        napi_throw_error(env, "EINVAL", "runUint8Async(handle, ArrayBuffer) requires 2 arguments");
        return nullptr;
    }
    int64_t id = 0;
    napi_get_value_int64(env, args[0], &id);

    void* in_ptr = nullptr;
    size_t in_len = 0;
    bool is_ab = false;
    napi_is_arraybuffer(env, args[1], &is_ab);
    if (is_ab) {
        napi_get_arraybuffer_info(env, args[1], &in_ptr, &in_len);
    } else {
        napi_typedarray_type tt;
        napi_value ab;
        size_t off = 0;
        if (napi_get_typedarray_info(env, args[1], &tt, &in_len, &in_ptr, &ab, &off) != napi_ok) {
            napi_throw_error(env, "EINVAL", "Second argument must be ArrayBuffer or Uint8Array");
            return nullptr;
        }
    }

    std::shared_ptr<ModelHolder> holder;
    {
        std::lock_guard<std::mutex> lk(g_models_mu);
        auto it = g_models.find(id);
        if (it != g_models.end()) holder = it->second;
    }
    if (!holder) {
        napi_throw_error(env, "ENOENT", "Invalid model handle");
        return nullptr;
    }

    auto* work = new AsyncRunWork();
    work->holder = std::move(holder);
    work->input_bytes.assign(static_cast<const uint8_t*>(in_ptr),
                             static_cast<const uint8_t*>(in_ptr) + in_len);

    napi_value promise;
    napi_create_promise(env, &work->deferred, &promise);
    napi_value name;
    napi_create_string_utf8(env, "rknn_run_async", NAPI_AUTO_LENGTH, &name);
    napi_create_async_work(env, nullptr, name, ExecuteRunWork, CompleteRunWork, work, &work->work);
    napi_queue_async_work(env, work->work);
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
        {"dupContext", nullptr, NapiDupContext, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"queryInfo", nullptr, NapiQueryInfo, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runUint8Async", nullptr, NapiRunUint8Async, nullptr, nullptr, nullptr, napi_default, nullptr},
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
