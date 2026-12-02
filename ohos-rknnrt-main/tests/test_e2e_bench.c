/*
 * End-to-end on-board NPU verification & benchmark for ohos-rknnrt:
 *  1. IPC ping RTT benchmark
 *  2. In-memory rknn_init (memfd, zero disk writes) & rknn_query
 *  3. Standard API (inputs_set + run + outputs_get, prealloc & dynamic alloc)
 *  4. Multi-core NPU scheduling (CORE_0 vs CORE_0_1_2)
 *  5. True hardware zero-copy DMA-BUF (rknn_create_mem + set_io_mem + mem_sync)
 *  6. Worker SIGKILL crash isolation & auto-recovery (embedded mode)
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ohos_rknnrt_bridge.h"
#include "rknn_api.h"

static double now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec * 1e-3;
}

static int cmp_double(const void* a, const void* b) {
    double da = *(const double*)a, db = *(const double*)b;
    return (da > db) - (da < db);
}

static void print_top5(const char* tag, const float* scores, int n) {
    int idx[5] = { -1, -1, -1, -1, -1 };
    float val[5] = { -1e30f, -1e30f, -1e30f, -1e30f, -1e30f };
    for (int i = 0; i < n; i++) {
        float v = scores[i];
        for (int k = 0; k < 5; k++) {
            if (v > val[k]) {
                for (int j = 4; j > k; j--) { val[j] = val[j - 1]; idx[j] = idx[j - 1]; }
                val[k] = v;
                idx[k] = i;
                break;
            }
        }
    }
    printf("[%s] Top-5:", tag);
    for (int k = 0; k < 5; k++) printf(" #%d=%.5f", idx[k], val[k]);
    printf("\n");
}

static uint8_t* read_all(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <model.rknn> <input.rgb> [--no-crash-test]\n", argv[0]);
        return 2;
    }
    const char* model_path = argv[1];
    const char* img_path = argv[2];
    int run_crash_test = 1;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--no-crash-test") == 0) run_crash_test = 0;
    }

    int32_t wpid = -1;
    double ts0 = now_us();
    int rc = rknn_ohos_bridge_ping(&wpid);
    double ts1 = now_us();
    printf("[1] Bridge spawn/connect: rc=%d worker_pid=%d elapsed=%.2f ms\n",
           rc, wpid, (ts1 - ts0) / 1000.0);
    if (rc != RKNN_SUCC) return 10;

    ohos_rknn_bridge_info_t binfo;
    if (rknn_ohos_bridge_get_info(&binfo) == RKNN_SUCC && binfo.is_daemon_mode) {
        run_crash_test = 0; /* never SIGKILL shared daemon */
    }

    double pings[500];
    for (int i = 0; i < 500; i++) {
        double a = now_us();
        if (rknn_ohos_bridge_ping(&wpid) != RKNN_SUCC) return 11;
        pings[i] = now_us() - a;
    }
    qsort(pings, 500, sizeof(double), cmp_double);
    printf("[2] IPC Ping (500x): min=%.1f us p50=%.1f us p99=%.1f us\n",
           pings[0], pings[250], pings[495]);

    size_t mlen = 0, ilen = 0;
    uint8_t* mbuf = read_all(model_path, &mlen);
    uint8_t* ibuf = read_all(img_path, &ilen);
    if (!mbuf || !ibuf) { fprintf(stderr, "failed reading input files\n"); return 3; }

    rknn_context ctx = 0;
    double ti0 = now_us();
    rc = rknn_init(&ctx, mbuf, (uint32_t)mlen, 0, NULL);
    double ti1 = now_us();
    printf("[3] In-memory rknn_init (%zu B): rc=%d elapsed=%.2f ms\n", mlen, rc, (ti1 - ti0) / 1000.0);
    if (rc != RKNN_SUCC) return 12;

    rknn_sdk_version ver;
    memset(&ver, 0, sizeof(ver));
    rknn_query(ctx, RKNN_QUERY_SDK_VERSION, &ver, sizeof(ver));
    printf("    SDK=[%s] DRV=[%s]\n", ver.api_version, ver.drv_version);

    rknn_tensor_attr out_attr;
    memset(&out_attr, 0, sizeof(out_attr));
    out_attr.index = 0;
    rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &out_attr, sizeof(out_attr));

    rknn_set_core_mask(ctx, RKNN_NPU_CORE_0);
    rknn_input inp;
    memset(&inp, 0, sizeof(inp));
    inp.index = 0;
    inp.type = RKNN_TENSOR_UINT8;
    inp.size = (uint32_t)ilen;
    inp.fmt = RKNN_TENSOR_NHWC;
    inp.buf = ibuf;

    float* std_out = (float*)calloc(out_attr.n_elems, sizeof(float));
    rknn_output outp;
    memset(&outp, 0, sizeof(outp));
    outp.want_float = 1;
    outp.is_prealloc = 1;
    outp.index = 0;
    outp.buf = std_out;
    outp.size = out_attr.n_elems * (uint32_t)sizeof(float);

    for (int i = 0; i < 5; i++) {
        rc = rknn_inputs_set(ctx, 1, &inp);
        rc |= rknn_run(ctx, NULL);
        rc |= rknn_outputs_get(ctx, 1, &outp, NULL);
        if (rc != RKNN_SUCC) return 20;
    }
    double lat[50];
    for (int i = 0; i < 50; i++) {
        double a = now_us();
        rc = rknn_inputs_set(ctx, 1, &inp);
        rc |= rknn_run(ctx, NULL);
        rc |= rknn_outputs_get(ctx, 1, &outp, NULL);
        lat[i] = (now_us() - a) / 1000.0;
        if (rc != RKNN_SUCC) return 21;
    }
    qsort(lat, 50, sizeof(double), cmp_double);
    double sum = 0;
    for (int i = 0; i < 50; i++) sum += lat[i];
    printf("[4] Standard API CORE_0 (50x): avg=%.3f ms p50=%.3f ms (%.1f FPS)\n",
           sum / 50.0, lat[25], 1000.0 / (sum / 50.0));
    print_top5("STD_API", std_out, (int)out_attr.n_elems);

    /* Dynamic alloc output + release */
    rknn_output dyn;
    memset(&dyn, 0, sizeof(dyn));
    dyn.want_float = 1;
    dyn.is_prealloc = 0;
    rc = rknn_inputs_set(ctx, 1, &inp) | rknn_run(ctx, NULL) | rknn_outputs_get(ctx, 1, &dyn, NULL);
    float max_dyn_diff = 0.0f;
    if (rc == RKNN_SUCC && dyn.buf) {
        float* df = (float*)dyn.buf;
        for (uint32_t i = 0; i < out_attr.n_elems; i++) {
            float d = fabsf(df[i] - std_out[i]);
            if (d > max_dyn_diff) max_dyn_diff = d;
        }
        rknn_outputs_release(ctx, 1, &dyn);
    }
    printf("    Dynamic output alloc: rc=%d max_diff=%.9g\n", rc, max_dyn_diff);
    if (rc != RKNN_SUCC || max_dyn_diff != 0.0f) return 22;

    /* Multi-core mask */
    rknn_set_core_mask(ctx, RKNN_NPU_CORE_0_1_2);
    double mc0 = now_us();
    for (int i = 0; i < 20; i++) {
        rknn_inputs_set(ctx, 1, &inp);
        rknn_run(ctx, NULL);
        rknn_outputs_get(ctx, 1, &outp, NULL);
    }
    double mc1 = now_us();
    printf("[5] CORE_0_1_2 (20x): avg=%.3f ms (%.1f FPS)\n",
           (mc1 - mc0) / 20000.0, 20000000.0 / (mc1 - mc0));

    /* True Zero-Copy DMA-BUF */
    rknn_context zctx = 0;
    rc = rknn_init(&zctx, mbuf, (uint32_t)mlen, 0, NULL);
    if (rc != RKNN_SUCC) return 30;
    rknn_tensor_attr zin, zout;
    memset(&zin, 0, sizeof(zin));
    zin.index = 0;
    rknn_query(zctx, RKNN_QUERY_NATIVE_INPUT_ATTR, &zin, sizeof(zin));
    zin.type = RKNN_TENSOR_UINT8;
    zin.fmt = RKNN_TENSOR_NHWC;
    zin.pass_through = 0;
    memset(&zout, 0, sizeof(zout));
    zout.index = 0;
    rknn_query(zctx, RKNN_QUERY_NATIVE_OUTPUT_ATTR, &zout, sizeof(zout));

    rknn_tensor_mem* in_mem = rknn_create_mem(zctx, zin.size_with_stride ? zin.size_with_stride : zin.size);
    rknn_tensor_mem* out_mem = rknn_create_mem(zctx, zout.size_with_stride ? zout.size_with_stride : zout.size);
    if (!in_mem || !out_mem) return 31;
    if (rknn_set_io_mem(zctx, in_mem, &zin) != RKNN_SUCC ||
        rknn_set_io_mem(zctx, out_mem, &zout) != RKNN_SUCC) return 32;
    memcpy(in_mem->virt_addr, ibuf, ilen < in_mem->size ? ilen : in_mem->size);
    for (int i = 0; i < 5; i++) {
        rknn_mem_sync(zctx, in_mem, RKNN_MEMORY_SYNC_TO_DEVICE);
        rknn_run(zctx, NULL);
        rknn_mem_sync(zctx, out_mem, RKNN_MEMORY_SYNC_FROM_DEVICE);
    }
    double zlat[50];
    for (int i = 0; i < 50; i++) {
        double a = now_us();
        rknn_mem_sync(zctx, in_mem, RKNN_MEMORY_SYNC_TO_DEVICE);
        rc = rknn_run(zctx, NULL);
        rknn_mem_sync(zctx, out_mem, RKNN_MEMORY_SYNC_FROM_DEVICE);
        zlat[i] = (now_us() - a) / 1000.0;
        if (rc != RKNN_SUCC) return 33;
    }
    qsort(zlat, 50, sizeof(double), cmp_double);
    double zsum = 0;
    for (int i = 0; i < 50; i++) zsum += zlat[i];
    printf("[6] Zero-Copy DMA-BUF (50x): fd=(%d,%d) avg=%.3f ms p50=%.3f ms (%.1f FPS)\n",
           in_mem->fd, out_mem->fd, zsum / 50.0, zlat[25], 1000.0 / (zsum / 50.0));

    float* zf = (float*)calloc(zout.n_elems, sizeof(float));
    if (zout.type == RKNN_TENSOR_INT8) {
        int8_t* p = (int8_t*)out_mem->virt_addr;
        for (uint32_t i = 0; i < zout.n_elems; i++) zf[i] = ((float)p[i] - (float)zout.zp) * zout.scale;
    } else if (zout.type == RKNN_TENSOR_UINT8) {
        uint8_t* p = (uint8_t*)out_mem->virt_addr;
        for (uint32_t i = 0; i < zout.n_elems; i++) zf[i] = ((float)p[i] - (float)zout.zp) * zout.scale;
    }
    print_top5("ZERO_COPY", zf, (int)zout.n_elems);
    free(zf);
    rknn_destroy_mem(zctx, in_mem);
    rknn_destroy_mem(zctx, out_mem);
    rknn_destroy(zctx);

    /* Crash isolation & auto-recovery (embedded mode only) */
    if (run_crash_test) {
        int32_t old_pid = -1, new_pid = -1;
        rknn_ohos_bridge_ping(&old_pid);
        kill((pid_t)old_pid, SIGKILL);
        usleep(50000);
        int dead_rc = rknn_run(ctx, NULL);
        rknn_context rctx = 0;
        int rec_rc = rknn_init(&rctx, mbuf, (uint32_t)mlen, 0, NULL);
        rknn_ohos_bridge_ping(&new_pid);
        int inf_rc = (rec_rc == RKNN_SUCC)
            ? (rknn_inputs_set(rctx, 1, &inp) | rknn_run(rctx, NULL) | rknn_outputs_get(rctx, 1, &outp, NULL))
            : -1;
        if (rec_rc == RKNN_SUCC) rknn_destroy(rctx);
        int ok = (dead_rc != RKNN_SUCC && rec_rc == RKNN_SUCC && inf_rc == RKNN_SUCC && new_pid != old_pid);
        printf("[7] Crash Isolation & Recovery: %d->%d dead_rc=%d rec_rc=%d inf_rc=%d -> %s\n",
               old_pid, new_pid, dead_rc, rec_rc, inf_rc, ok ? "PASS" : "FAIL");
        if (!ok) return 40;
    } else {
        rknn_destroy(ctx);
        printf("[7] Crash Isolation skipped (daemon mode or --no-crash-test)\n");
    }

    free(std_out);
    free(mbuf);
    free(ibuf);
    printf("E2E_BENCH_PASS\n");
    return 0;
}
