/*
 * Multi-core concurrent NPU benchmark & stress test for ohos-rknnrt v0.2.0.
 *
 * Tests:
 *  1. Single-thread baseline (CORE_0)
 *  2. 3-thread independent rknn_init() parallel execution (CORE_0 / CORE_1 / CORE_2)
 *  3. 3-thread weight-shared rknn_dup_context() parallel execution (Standard API)
 *  4. 3-thread weight-shared rknn_dup_context() parallel execution (Zero-Copy DMA-BUF)
 *  5. Zero-copy memfd init (rknn_ohos_bridge_init_from_fd)
 *  6. Channel & context cleanup verification (active_contexts==0, active_channels==1)
 *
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
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "ohos_rknnrt_bridge.h"
#include "rknn_api.h"

/* ---- dma_heap (system) allocation for the zero-copy heap path ----
 * OHOS kernel UAPI differs from upstream: 24-byte struct, _IOWR */
#define DMA_HEAP_IOCTL_ALLOC 0xC0184800ul /* _IOWR('H', 0, 24) */
struct dma_heap_alloc_data { uint64_t len; uint32_t fd; uint32_t fd_flags; uint64_t heap_flags; };

static int dma_heap_alloc(size_t size, void** out_va) {
    int heapfd = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    if (heapfd < 0) { fprintf(stderr, "[bench] heap open failed errno=%d\n", errno); return -1; }
    struct dma_heap_alloc_data d;
    memset(&d, 0, sizeof(d));
    d.len = (uint64_t)((size + 4095) & ~4095ul);
    d.fd_flags = 0x2u; /* O_RDWR — fd_flags=0 yields a read-only dmabuf (mmap EACCES) */
    if (ioctl(heapfd, DMA_HEAP_IOCTL_ALLOC, &d) != 0) {
        fprintf(stderr, "[bench] heap ioctl failed len=%zu errno=%d\n", (size_t)d.len, errno);
        close(heapfd);
        return -1;
    }
    close(heapfd);
    void* va = mmap(NULL, d.len, PROT_READ | PROT_WRITE, MAP_SHARED, (int)d.fd, 0);
    if (va == MAP_FAILED) {
        fprintf(stderr, "[bench] heap mmap failed fd=%d len=%zu errno=%d\n", (int)d.fd, (size_t)d.len, errno);
        close((int)d.fd);
        return -1;
    }
    return (int)d.fd;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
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

static int argmax_f32(const float* p, int n, float* out_val) {
    int best = 0;
    float bv = p[0];
    for (int i = 1; i < n; i++) {
        if (p[i] > bv) { bv = p[i]; best = i; }
    }
    if (out_val) *out_val = bv;
    return best;
}

typedef struct {
    int             tid;
    rknn_context    ctx;
    const uint8_t*  img_buf;
    size_t          img_len;
    uint32_t        out_elems;
    int             iters;
    int             use_zero_copy;
    pthread_barrier_t* barrier;
    int             rc;
    int             top1_idx;
    float           top1_val;
    double          elapsed_ms;
} worker_arg_t;

static void* bench_thread(void* p) {
    worker_arg_t* a = (worker_arg_t*)p;
    a->rc = 0;
    a->top1_idx = -1;
    a->top1_val = 0.0f;

    if (!a->use_zero_copy) {
        rknn_input inp;
        memset(&inp, 0, sizeof(inp));
        inp.index = 0;
        inp.type = RKNN_TENSOR_UINT8;
        inp.size = (uint32_t)a->img_len;
        inp.fmt = RKNN_TENSOR_NHWC;
        inp.buf = (void*)a->img_buf;

        float* out_buf = (float*)calloc(a->out_elems, sizeof(float));
        rknn_output outp;
        memset(&outp, 0, sizeof(outp));
        outp.want_float = 1;
        outp.is_prealloc = 1;
        outp.index = 0;
        outp.buf = out_buf;
        outp.size = a->out_elems * (uint32_t)sizeof(float);

        /* Warmup */
        for (int i = 0; i < 5; i++) {
            a->rc = rknn_inputs_set(a->ctx, 1, &inp) | rknn_run(a->ctx, NULL) | rknn_outputs_get(a->ctx, 1, &outp, NULL);
            if (a->rc != RKNN_SUCC) { free(out_buf); return NULL; }
        }
        pthread_barrier_wait(a->barrier);
        double t0 = now_ms();
        for (int i = 0; i < a->iters; i++) {
            a->rc = rknn_inputs_set(a->ctx, 1, &inp) | rknn_run(a->ctx, NULL) | rknn_outputs_get(a->ctx, 1, &outp, NULL);
            if (a->rc != RKNN_SUCC) break;
        }
        a->elapsed_ms = now_ms() - t0;
        a->top1_idx = argmax_f32(out_buf, (int)a->out_elems, &a->top1_val);
        free(out_buf);
    } else {
        rknn_tensor_attr zin, zout;
        memset(&zin, 0, sizeof(zin));
        zin.index = 0;
        rknn_query(a->ctx, RKNN_QUERY_NATIVE_INPUT_ATTR, &zin, sizeof(zin));
        zin.type = RKNN_TENSOR_UINT8;
        zin.fmt = RKNN_TENSOR_NHWC;
        zin.pass_through = 0;

        memset(&zout, 0, sizeof(zout));
        zout.index = 0;
        rknn_query(a->ctx, RKNN_QUERY_NATIVE_OUTPUT_ATTR, &zout, sizeof(zout));

        static int use_heap = -1;
        if (use_heap < 0) use_heap = (getenv("RKNN_ZC_HEAP") != NULL);

        rknn_tensor_mem* in_mem = NULL;
        rknn_tensor_mem* out_mem = NULL;
        int heap_in_fd = -1, heap_out_fd = -1;
        void* heap_in_va = NULL, *heap_out_va = NULL;
        uint32_t in_sz = zin.size_with_stride ? zin.size_with_stride : zin.size;
        uint32_t out_sz = zout.size_with_stride ? zout.size_with_stride : zout.size;
        if (use_heap) {
            /* P4 v2: user-owned dma-heap buffers + rknn_create_mem_from_fd —
             * bypasses the runtime's ALLOC_INSIDE pool whose fd-sharing
             * semantics break across the proxy/worker process boundary */
            heap_in_fd = dma_heap_alloc(in_sz, &heap_in_va);
            heap_out_fd = dma_heap_alloc(out_sz, &heap_out_va);
            if (heap_in_fd < 0 || heap_out_fd < 0) {
                fprintf(stderr, "[bench] dma_heap alloc failed errno=%d\n", errno);
                if (heap_in_fd >= 0) close(heap_in_fd);
                if (heap_out_fd >= 0) close(heap_out_fd);
                a->rc = RKNN_ERR_MALLOC_FAIL;
                return NULL;
            }
            in_mem = rknn_create_mem_from_fd(a->ctx, heap_in_fd, heap_in_va, in_sz, 0);
            out_mem = rknn_create_mem_from_fd(a->ctx, heap_out_fd, heap_out_va, out_sz, 0);
        } else {
            in_mem = rknn_create_mem(a->ctx, in_sz);
            out_mem = rknn_create_mem(a->ctx, out_sz);
        }
        if (!in_mem || !out_mem) { a->rc = RKNN_ERR_MALLOC_FAIL; return NULL; }

        a->rc = rknn_set_io_mem(a->ctx, in_mem, &zin) | rknn_set_io_mem(a->ctx, out_mem, &zout);
        if (a->rc != RKNN_SUCC) {
            rknn_destroy_mem(a->ctx, in_mem);
            rknn_destroy_mem(a->ctx, out_mem);
            return NULL;
        }
        memcpy(in_mem->virt_addr, a->img_buf, a->img_len < in_mem->size ? a->img_len : in_mem->size);

        for (int i = 0; i < 5; i++) {
            rknn_mem_sync(a->ctx, in_mem, RKNN_MEMORY_SYNC_TO_DEVICE);
            a->rc = rknn_run(a->ctx, NULL);
            rknn_mem_sync(a->ctx, out_mem, RKNN_MEMORY_SYNC_FROM_DEVICE);
            if (a->rc != RKNN_SUCC) break;
        }
        pthread_barrier_wait(a->barrier);
        double t0 = now_ms();
        for (int i = 0; i < a->iters && a->rc == RKNN_SUCC; i++) {
            rknn_mem_sync(a->ctx, in_mem, RKNN_MEMORY_SYNC_TO_DEVICE);
            a->rc = rknn_run(a->ctx, NULL);
            rknn_mem_sync(a->ctx, out_mem, RKNN_MEMORY_SYNC_FROM_DEVICE);
        }
        a->elapsed_ms = now_ms() - t0;

        float* zf = (float*)calloc(zout.n_elems, sizeof(float));
        if (zout.type == RKNN_TENSOR_INT8) {
            int8_t* q = (int8_t*)out_mem->virt_addr;
            for (uint32_t i = 0; i < zout.n_elems; i++) zf[i] = ((float)q[i] - (float)zout.zp) * zout.scale;
        } else if (zout.type == RKNN_TENSOR_UINT8) {
            uint8_t* q = (uint8_t*)out_mem->virt_addr;
            for (uint32_t i = 0; i < zout.n_elems; i++) zf[i] = ((float)q[i] - (float)zout.zp) * zout.scale;
        }
        a->top1_idx = argmax_f32(zf, (int)zout.n_elems, &a->top1_val);
        free(zf);
        rknn_destroy_mem(a->ctx, in_mem);
        rknn_destroy_mem(a->ctx, out_mem);
        if (use_heap) {
            munmap(heap_in_va, (size_t)((in_sz + 4095) & ~4095ul));
            munmap(heap_out_va, (size_t)((out_sz + 4095) & ~4095ul));
            close(heap_in_fd);
            close(heap_out_fd);
        }
    }
    return NULL;
}

static double run_parallel(const char* label, rknn_context ctxs[3], int n_threads,
                           const uint8_t* img_buf, size_t img_len, uint32_t out_elems,
                           int iters_per_thread, int use_zero_copy, int expected_top1,
                           int* out_top1) {
    pthread_t th[3];
    worker_arg_t args[3];
    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, (unsigned)(n_threads + 1));

    for (int i = 0; i < n_threads; i++) {
        memset(&args[i], 0, sizeof(args[i]));
        args[i].tid = i;
        args[i].ctx = ctxs[i];
        args[i].img_buf = img_buf;
        args[i].img_len = img_len;
        args[i].out_elems = out_elems;
        args[i].iters = iters_per_thread;
        args[i].use_zero_copy = use_zero_copy;
        args[i].barrier = &barrier;
        pthread_create(&th[i], NULL, bench_thread, &args[i]);
    }
    pthread_barrier_wait(&barrier);
    double wall0 = now_ms();
    for (int i = 0; i < n_threads; i++) pthread_join(th[i], NULL);
    double wall_ms = now_ms() - wall0;
    pthread_barrier_destroy(&barrier);

    int total_infs = n_threads * iters_per_thread;
    double agg_fps = (double)total_infs * 1000.0 / wall_ms;
    int all_ok = 1;
    for (int i = 0; i < n_threads; i++) {
        if (args[i].rc != RKNN_SUCC || (expected_top1 >= 0 && args[i].top1_idx != expected_top1)) {
            all_ok = 0;
        }
    }
    if (out_top1) *out_top1 = args[0].top1_idx;
    ohos_rknn_bridge_info_t info;
    rknn_ohos_bridge_get_info(&info);
    printf("[%s] %d threads x %d iters = %d infs | wall=%.1f ms | aggregate=%.1f FPS | channels=%u ctxs=%u | top1=#%d(%.4f) -> %s\n",
           label, n_threads, iters_per_thread, total_infs, wall_ms, agg_fps,
           info.active_channels, info.active_contexts, args[0].top1_idx, args[0].top1_val,
           all_ok ? "PASS" : "FAIL");
    return all_ok ? agg_fps : -1.0;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <model.rknn> <input.rgb> [iters_per_thread=100]\n", argv[0]);
        return 2;
    }
    const char* model_path = argv[1];
    const char* img_path = argv[2];
    int iters = (argc > 3) ? atoi(argv[3]) : 100;
    if (iters < 10) iters = 10;

    size_t mlen = 0, ilen = 0;
    uint8_t* mbuf = read_all(model_path, &mlen);
    uint8_t* ibuf = read_all(img_path, &ilen);
    if (!mbuf || !ibuf) { fprintf(stderr, "failed reading input files\n"); return 3; }

    const rknn_core_mask cores[3] = { RKNN_NPU_CORE_0, RKNN_NPU_CORE_1, RKNN_NPU_CORE_2 };

    /* 1. Single-thread baseline */
    rknn_context base_ctx = 0;
    if (rknn_init(&base_ctx, mbuf, (uint32_t)mlen, 0, NULL) != RKNN_SUCC) return 10;
    rknn_set_core_mask(base_ctx, RKNN_NPU_CORE_0);
    rknn_tensor_attr out_attr;
    memset(&out_attr, 0, sizeof(out_attr));
    out_attr.index = 0;
    rknn_query(base_ctx, RKNN_QUERY_OUTPUT_ATTR, &out_attr, sizeof(out_attr));

    rknn_context one[3] = { base_ctx, 0, 0 };
    int base_top1 = -1;
    double fps_1t = run_parallel("1T_STD_CORE0", one, 1, ibuf, ilen, out_attr.n_elems, iters, 0, -1, &base_top1);
    rknn_destroy(base_ctx);
    if (fps_1t <= 0) return 11;

    /* 2. 3-thread independent rknn_init() — golden top1 taken from the 1T run
     * (a hard-coded class id breaks whenever the test image differs) */
    rknn_context ind[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        if (rknn_init(&ind[i], mbuf, (uint32_t)mlen, 0, NULL) != RKNN_SUCC) return 20;
        rknn_set_core_mask(ind[i], cores[i]);
    }
    double fps_3t_ind = run_parallel("3T_INITx3_STD", ind, 3, ibuf, ilen, out_attr.n_elems, iters, 0, base_top1, NULL);
    for (int i = 0; i < 3; i++) rknn_destroy(ind[i]);
    if (fps_3t_ind <= 0) return 21;

    /* 3. 3-thread weight-shared rknn_dup_context() (Standard API) */
    rknn_context dup_c[3] = {0, 0, 0};
    if (rknn_init(&dup_c[0], mbuf, (uint32_t)mlen, 0, NULL) != RKNN_SUCC) return 30;
    if (rknn_dup_context(&dup_c[0], &dup_c[1]) != RKNN_SUCC) return 31;
    if (rknn_dup_context(&dup_c[0], &dup_c[2]) != RKNN_SUCC) return 32;
    for (int i = 0; i < 3; i++) rknn_set_core_mask(dup_c[i], cores[i]);
    double fps_3t_dup = run_parallel("3T_DUPCTX_STD", dup_c, 3, ibuf, ilen, out_attr.n_elems, iters, 0, base_top1, NULL);

    /* 3b. single-thread zero-copy sanity check on the first dup context */
    rknn_context zc1[3] = { dup_c[0], 0, 0 };
    run_parallel("1T_DUPCTX_ZC ", zc1, 1, ibuf, ilen, out_attr.n_elems, iters, 1, base_top1, NULL);

    /* 4. 3-thread weight-shared rknn_dup_context() (Zero-Copy DMA-BUF) */
    double fps_3t_zc = run_parallel("3T_DUPCTX_ZC ", dup_c, 3, ibuf, ilen, out_attr.n_elems, iters, 1, base_top1, NULL);
    for (int i = 0; i < 3; i++) rknn_destroy(dup_c[i]);
    if (fps_3t_dup <= 0 || fps_3t_zc <= 0) return 33;

    /* 5. Zero-copy model init from caller memfd */
#ifdef __NR_memfd_create
    int mfd = (int)syscall(__NR_memfd_create, "caller_model", 1u);
#else
    int mfd = (int)syscall(279, "caller_model", 1u);
#endif
    int fd_init_ok = 0;
    if (mfd >= 0 && ftruncate(mfd, (off_t)mlen) == 0) {
        void* mp = mmap(NULL, mlen, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
        if (mp != MAP_FAILED) {
            memcpy(mp, mbuf, mlen);
            munmap(mp, mlen);
            rknn_context fctx = 0;
            double t0 = now_ms();
            int frc = rknn_ohos_bridge_init_from_fd(&fctx, mfd, (uint32_t)mlen, 0, NULL);
            double dt = now_ms() - t0;
            if (frc == RKNN_SUCC) {
                rknn_destroy(fctx);
                fd_init_ok = 1;
            }
            printf("[MEMFD_ZERO_COPY_INIT] rc=%d elapsed=%.2f ms -> %s\n", frc, dt, fd_init_ok ? "PASS" : "FAIL");
        }
        close(mfd);
    }
    if (!fd_init_ok) return 40;

    /* 6. Verify zero leaked channels/contexts after all destroys */
    usleep(50000);
    ohos_rknn_bridge_info_t end_info;
    rknn_ohos_bridge_get_info(&end_info);
    int clean_ok = (end_info.active_contexts == 0 && end_info.active_mems == 0 && end_info.active_channels == 1);
    printf("[CLEANUP_CHECK] active_contexts=%u active_mems=%u active_channels=%u -> %s\n",
           end_info.active_contexts, end_info.active_mems, end_info.active_channels,
           clean_ok ? "PASS" : "FAIL");

    printf("SUMMARY: 1T=%.1f FPS | 3T_INITx3=%.1f FPS (%.2fx) | 3T_DUP_STD=%.1f FPS (%.2fx) | 3T_DUP_ZC=%.1f FPS (%.2fx)\n",
           fps_1t, fps_3t_ind, fps_3t_ind / fps_1t,
           fps_3t_dup, fps_3t_dup / fps_1t,
           fps_3t_zc, fps_3t_zc / fps_1t);

    free(mbuf);
    free(ibuf);
    if (!clean_ok) return 50;
    printf("MULTICORE_BENCH_PASS\n");
    return 0;
}
