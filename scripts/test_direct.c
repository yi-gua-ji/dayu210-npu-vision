#include <stdio.h>
#include <dlfcn.h>
#include <string.h>

typedef int (*init_fn)(unsigned long*, void*, unsigned int, unsigned int, void*);
typedef void* (*dlopen_fn)(const char*, int);

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: %s <librknnrt.so> <model.rknn>\n", argv[0]); return 2; }
    void* h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("dlopen(%s) failed: %s\n", argv[1], dlerror()); return 1; }
    printf("dlopen OK\n");
    init_fn init = (init_fn)dlsym(h, "rknn_init");
    if (!init) { printf("dlsym rknn_init failed: %s\n", dlerror()); return 1; }
    unsigned long ctx = 0;
    int rc = init(&ctx, (void*)argv[2], 0, 0, 0);
    printf("rknn_init(path) rc=%d ctx=0x%lx\n", rc, ctx);
    return rc == 0 ? 0 : 1;
}
