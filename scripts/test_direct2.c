#include <stdio.h>
#include <dlfcn.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include "rknn_api.h"

typedef int (*init_fn)(rknn_context*, void*, uint32_t, uint32_t, rknn_init_extend*);
typedef int (*inputs_set_fn)(rknn_context, rknn_input*, uint32_t);
typedef int (*run_fn)(rknn_context, void*);
typedef int (*outputs_get_fn)(rknn_context, uint32_t, rknn_output*, void*);
typedef int (*query_fn)(rknn_context, rknn_query_cmd, void*, uint32_t);

int main(int argc, char** argv) {
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);
    if (argc < 3) { printf("usage: %s <librknnrt.so> <model.rknn> <input.rgb>\n", argv[0]); return 2; }
    void* h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("dlopen failed: %s\n", dlerror()); return 1; }
    init_fn init = (init_fn)dlsym(h, "rknn_init");
    inputs_set_fn in_set = (inputs_set_fn)dlsym(h, "rknn_inputs_set");
    run_fn run = (run_fn)dlsym(h, "rknn_run");
    outputs_get_fn out_get = (outputs_get_fn)dlsym(h, "rknn_outputs_get");
    query_fn query = (query_fn)dlsym(h, "rknn_query");
    if (!init || !in_set || !run || !out_get) { printf("dlsym failed\n"); return 1; }

    rknn_context ctx = 0;
    /* load model via memfd+mmap exactly like the ohos-rknnrt worker */
    FILE* mf = fopen(argv[2], "rb");
    if (!mf) { printf("open model failed\n"); return 1; }
    fseek(mf, 0, SEEK_END);
    long mlen = ftell(mf);
    fseek(mf, 0, SEEK_SET);
    int mfd = memfd_create("rknn_model", 0);
    if (mfd < 0) { printf("memfd failed errno=%d\n", errno); return 1; }
    if (ftruncate(mfd, mlen) != 0) { printf("ftruncate failed\n"); return 1; }
    void* mbuf = mmap(NULL, (size_t)mlen, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (mbuf == MAP_FAILED) { printf("model mmap failed\n"); return 1; }
    if (fread(mbuf, 1, mlen, mf) != (size_t)mlen) { printf("model read failed\n"); }
    fclose(mf);
    mprotect(mbuf, (size_t)mlen, PROT_READ);
    int rc = init(&ctx, mbuf, (uint32_t)mlen, 0, NULL);
    printf("rknn_init(memfd, %ld) rc=%d ctx=0x%lx\n", mlen, rc, (unsigned long)ctx);
    if (rc != 0) return 1;

    rknn_input_output_num io_num;
    query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    printf("inputs=%u outputs=%u\n", io_num.n_input, io_num.n_output);

    rknn_tensor_attr in_attr;
    memset(&in_attr, 0, sizeof(in_attr));
    in_attr.index = 0;
    query(ctx, RKNN_QUERY_INPUT_ATTR, &in_attr, sizeof(in_attr));
    printf("in_attr: dims=[%u,%u,%u,%u] size=%u fmt=%d type=%d qnt=%d\n",
           in_attr.dims[0], in_attr.dims[1], in_attr.dims[2], in_attr.dims[3],
           in_attr.size, in_attr.fmt, in_attr.type, in_attr.qnt_type);

    FILE* f = fopen(argv[3], "rb");
    if (!f) { printf("open input failed\n"); return 1; }
    size_t isz = in_attr.size; /* model-declared input byte size */
    unsigned char* img = malloc(isz);
    size_t got = fread(img, 1, isz, f);
    fclose(f);
    printf("input file read %zu / need %u bytes\n", got, in_attr.size);
    if (fread(img, 1, isz, f) != isz) { printf("short read\n"); }
    fclose(f);

    rknn_input in;
    memset(&in, 0, sizeof(in));
    in.index = 0;
    in.buf = img;
    in.size = (uint32_t)isz;
    in.pass_through = 0;
    in.type = RKNN_TENSOR_UINT8;
    in.fmt = RKNN_TENSOR_NHWC;
    rc = in_set(ctx, &in, 1);
    printf("inputs_set rc=%d (UINT8/NHWC)\n", rc);
    if (rc != 0) {
        /* variant probes to find what official librknnrt accepts */
        int t2 = in.type;
        in.type = RKNN_TENSOR_FLOAT32; rc = in_set(ctx, &in, 1);
        printf("inputs_set rc=%d (FLOAT32/NHWC)\n", rc);
        in.type = RKNN_TENSOR_INT8; rc = in_set(ctx, &in, 1);
        printf("inputs_set rc=%d (INT8/NHWC)\n", rc);
        in.type = RKNN_TENSOR_UINT8; in.fmt = RKNN_TENSOR_NCHW; rc = in_set(ctx, &in, 1);
        printf("inputs_set rc=%d (UINT8/NCHW)\n", rc);
        in.fmt = RKNN_TENSOR_NHWC; in.pass_through = 1; rc = in_set(ctx, &in, 1);
        printf("inputs_set rc=%d (UINT8/NHWC pass_through)\n", rc);
        in.pass_through = 0; in.type = t2;
        (void)t2;
    }
    rc = run(ctx, NULL);
    printf("run rc=%d\n", rc);

    rknn_output outs[9];
    memset(outs, 0, sizeof(outs));
    for (int i = 0; i < 9; i++) { outs[i].want_float = 1; outs[i].index = i; }
    rc = out_get(ctx, 9, outs, NULL);
    printf("outputs_get rc=%d\n", rc);
    for (int i = 0; i < 9 && i < (int)io_num.n_output; i++) {
        float* v = (float*)outs[i].buf;
        printf("out[%d] size=%u first4: %.4f %.4f %.4f %.4f\n", i, outs[i].size, v[0], v[1], v[2], v[3]);
    }
    return 0;
}
