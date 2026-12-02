#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <sys/types.h>

/*
 * RKNPU ioctl compatibility shim for OpenHarmony DRM render nodes.
 *
 * Legacy librknnrt talks to /dev/rknpu via raw ioctls _IOWR('r', nr, T)
 * and mmaps model buffers using obj_addr returned by MEM_CREATE.
 * On OpenHarmony, /dev/rknpu is a DRM render node (renderD129) which only
 * accepts _IOWR('d', 0x40 + nr, T) DRM ioctls and requires MEM_MAP to get
 * a fake mmap offset.
 *
 * This shim:
 *  1. Translates raw 'r' ioctls (nr 0..5) to DRM 'd' 0x40+nr ioctls.
 *  2. Records (fd, obj_addr, handle) from successful MEM_CREATE responses.
 *  3. Intercepts mmap() with offset == obj_addr on a tracked fd, performs
 *     MEM_MAP to get the fake offset, and mmaps with it instead.
 */

struct rknpu_mem_create_shim {
    unsigned int handle;
    unsigned int flags;
    unsigned long size;
    unsigned long obj_addr;
    unsigned long dma_addr;
    unsigned long sram_size;
    int iommu_domain_id;
    unsigned int core_mask;
};

struct rknpu_mem_map_shim {
    unsigned int handle;
    unsigned int reserved;
    unsigned long offset;
};

#define RKNPU_MEM_CREATE_CMD 0xC0306442ul
#define RKNPU_MEM_MAP_CMD    0xC0106443ul

#define TRACK_MAX 1024
struct track_entry {
    int used;
    int fd;
    unsigned long obj_addr;
    unsigned long dma_addr;
    unsigned int handle;
    unsigned long size;
    unsigned int seq;
    long tid; /* creating thread: rknn_init pairs MEM_CREATE->mmap on the caller thread */
};
static struct track_entry g_track[TRACK_MAX];
static unsigned int g_seq;
static pthread_mutex_t g_track_mu = PTHREAD_MUTEX_INITIALIZER;

/* ---------- ioctl statistics (RKNN_SHIM_STATS=1) ----------
 * Per-opcode counters for the RKNPU driver (DRM 'd', nr 0x40..0x45) plus a
 * histogram of the core_mask field reported by MEM_CREATE. Dumped at exit —
 * first-hand evidence of whether the closed-source runtime ever issues true
 * multi-core (0x7) submissions or round-robins single-core tasks. */
#define STAT_NR_MAX 8
static unsigned long g_opcount[STAT_NR_MAX];
static unsigned long g_maskcount[16];
static unsigned long g_total_mem;
static int g_stats_on;
static int g_submit_dumps;
static unsigned long g_submitmask[16];
static unsigned long g_submit_total;

static int (*real_ioctl)(int, unsigned long, void*) = 0;
static void* (*real_mmap)(void*, size_t, int, int, int, long) = 0;

static int is_mem_create(unsigned long cmd) {
    unsigned int type = (cmd >> 8) & 0xFFu;
    unsigned int nr = cmd & 0xFFu;
    return type == 0x64u && nr == 0x42u;
}
static int is_mem_map(unsigned long cmd) {
    unsigned int type = (cmd >> 8) & 0xFFu;
    unsigned int nr = cmd & 0xFFu;
    return type == 0x64u && nr == 0x43u;
}

static unsigned long translate_rknpu_ioctl(unsigned long request) {
    unsigned int dir  = (request >> 30) & 0x3u;
    unsigned int size = (request >> 16) & 0x3FFFu;
    unsigned int type = (request >> 8) & 0xFFu;
    unsigned int nr   = request & 0xFFu;
    if (dir == 3u && type == 0x72u && nr <= 0x05u) {
        return ((unsigned long)dir << 30) | ((unsigned long)size << 16) |
               (0x64ul << 8) | (nr + 0x40ul);
    }
    return request;
}

static void track_add(int fd, unsigned long obj_addr, unsigned long dma_addr, unsigned int handle, unsigned long size) {
    long tid = syscall(SYS_gettid);
    pthread_mutex_lock(&g_track_mu);
    for (int i = 0; i < TRACK_MAX; i++) {
        if (!g_track[i].used) {
            g_track[i].used = 1;
            g_track[i].fd = fd;
            g_track[i].obj_addr = obj_addr;
            g_track[i].dma_addr = dma_addr;
            g_track[i].handle = handle;
            g_track[i].size = size;
            g_track[i].seq = ++g_seq;
            g_track[i].tid = tid;
            pthread_mutex_unlock(&g_track_mu);
            return;
        }
    }
    pthread_mutex_unlock(&g_track_mu);
}

static struct track_entry* track_find(int fd, unsigned long offset) {
    for (int i = 0; i < TRACK_MAX; i++) {
        if (g_track[i].used && g_track[i].fd == fd &&
            (g_track[i].obj_addr == offset || g_track[i].dma_addr == offset))
            return &g_track[i];
    }
    return 0;
}

int open64(const char* path, int flags, ...) {
    static int (*real_open)(const char*, int, ...) = 0;
    if (!real_open) real_open = (int (*)(const char*, int, ...))dlsym(RTLD_NEXT, "open");
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    int fd = (flags & O_CREAT) ? real_open(path, flags, mode) : real_open(path, flags);
    if (getenv("RKNN_SHIM_LOG")) {
        fprintf(stderr, "[shim] open(%s) = %d\n", path, fd);
    }
    return fd;
}

int openat(int dirfd, const char* path, int flags, ...) {
    static int (*real_openat)(int, const char*, int, ...) = 0;
    if (!real_openat) real_openat = (int (*)(int, const char*, int, ...))dlsym(RTLD_NEXT, "openat");
    mode_t mode = 0;
    va_list ap;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    int fd = real_openat(dirfd, path, flags, mode);
    int dbg = getenv("RKNN_SHIM_LOG") ? 1 : 0;
    if (dbg && path && (strstr(path, ".rknn") || strstr(path, "/dev/"))) {
        fprintf(stderr, "[shim] openat(%s, flags=%#x) = %d\n", path, flags, fd);
    }
    return fd;
}

static int g_rkfd = -1; /* rknpu device fd, learned from ACTION/MEM_CREATE ioctls */

static void shim_stats_dump(void);

__attribute__((constructor)) static void shim_stats_ctor(void) {
    g_stats_on = getenv("RKNN_SHIM_STATS") ? 1 : 0;
}

__attribute__((destructor)) static void shim_stats_fini(void) {
    shim_stats_dump();
}

/* Exported so the worker can flush stats before exiting: the parent usually
 * exits first and PDEATHSIG(SIGKILL) bypasses destructors. */
__attribute__((visibility("default")))
void rknn_shim_stats_dump(void) {
    shim_stats_dump();
}

static void stats_init(void) {
    if (!g_stats_on) g_stats_on = getenv("RKNN_SHIM_STATS") ? 1 : 0;
}

static unsigned long round_up4096(unsigned long v) {
    return (v + 4095ul) & ~4095ul;
}

/* find tracked entry whose page-rounded size matches this mmap length.
 * Scope first to buffers created on the CURRENT thread: rknn_init pairs
 * MEM_CREATE -> mmap synchronously on the caller thread, so with several
 * contexts initialising concurrently (multi-worker / 3T bench) the
 * per-thread scope fully disambiguates same-size buffer collisions.
 * Falls back to global newest-match for single-threaded legacy paths
 * (e.g. the three same-size seg branch buffers of yolov8-seg). */
static struct track_entry* track_find_by_len(size_t length) {
    unsigned long want = round_up4096(length);
    long tid = syscall(SYS_gettid);
    struct track_entry* best = 0;
    pthread_mutex_lock(&g_track_mu);
    for (int i = 0; i < TRACK_MAX; i++) {
        if (g_track[i].used && g_track[i].size == want && g_track[i].tid == tid) {
            if (!best || g_track[i].seq > best->seq) best = &g_track[i];
        }
    }
    if (!best) {
        for (int i = 0; i < TRACK_MAX; i++) {
            if (g_track[i].used && g_track[i].size == want) {
                if (!best || g_track[i].seq > best->seq) best = &g_track[i];
            }
        }
    }
    pthread_mutex_unlock(&g_track_mu);
    return best; /* entries are write-once and never removed */
}

static void* mmap_via_npu(struct track_entry* e, void* addr, size_t length, int prot, int flags, int dbg) {
    struct rknpu_mem_map_shim mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = e->handle;
    int rc = real_ioctl(e->fd, RKNPU_MEM_MAP_CMD, &mm);
    if (dbg) fprintf(stderr, "[shim] redirect tid=%ld MEM_MAP handle=%u(rcreate_tid=%ld) rc=%d offset=%#lx\n",
                     syscall(SYS_gettid), e->handle, e->tid, rc, mm.offset);
    if (rc != 0) return MAP_FAILED;
    return real_mmap(addr, length, prot, flags, e->fd, (long)mm.offset);
}

static void shim_stats_dump(void) {
    if (!g_stats_on) return;
    fprintf(stderr, "[shim-stats] rknpu ioctl counts (nr = opcode - 0x40):\n");
    static const char* names[STAT_NR_MAX] = { "?0", "?1(submit?)", "MEM_CREATE", "MEM_MAP", "?4", "?5", "?6", "?7" };
    for (int i = 0; i < STAT_NR_MAX; i++) {
        if (g_opcount[i]) fprintf(stderr, "[shim-stats]   nr=%d %-14s %lu\n", i, names[i], g_opcount[i]);
    }
    fprintf(stderr, "[shim-stats] MEM_CREATE core_mask histogram (total %lu):\n", g_total_mem);
    for (int m = 0; m < 16; m++) {
        if (g_maskcount[m]) fprintf(stderr, "[shim-stats]   core_mask=%#x  %lu\n", m, g_maskcount[m]);
    }
    fprintf(stderr, "[shim-stats] SUBMIT per-task core_mask histogram @+0x38 (total %lu):\n", g_submit_total);
    for (int m = 0; m < 16; m++) {
        if (g_submitmask[m]) fprintf(stderr, "[shim-stats]   core_mask=%#x  %lu\n", m, g_submitmask[m]);
    }
}

int ioctl(int fd, unsigned long request, ...) {
    if (!real_ioctl) real_ioctl = (int (*)(int, unsigned long, void*))dlsym(RTLD_NEXT, "ioctl");
    stats_init();
    va_list ap;
    va_start(ap, request);
    void* arg = va_arg(ap, void*);
    va_end(ap);

    unsigned long cmd = translate_rknpu_ioctl(request);
    int rc = real_ioctl(fd, cmd, arg);
    if (rc == 0) {
        /* remember the rknpu device fd from any successful driver ioctl
         * (DRM 'd' type 0x64, nr 0x40..0x45); NOTE: ioctl encoding has
         * type at bits 15..8 and nr at bits 7..0 */
        unsigned int t = (cmd >> 8) & 0xFFu;
        unsigned int n = cmd & 0xFFu;
        if (t == 0x64u && n >= 0x40u && n <= 0x45u)
            g_rkfd = fd;
        if (g_stats_on && t == 0x64u && n >= 0x40u && n - 0x40u < STAT_NR_MAX) {
            g_opcount[n - 0x40u]++;
            if (is_mem_create(cmd) && arg) {
                struct rknpu_mem_create_shim* c = (struct rknpu_mem_create_shim*)arg;
                unsigned int m = c->core_mask & 0xFu;
                g_maskcount[m]++;
                g_total_mem++;
            }
            /* hexdump the first few SUBMIT args (opcode 0x41) to reverse the
             * legacy task struct layout (per-task core_mask field) */
            if (n == 0x41u && arg) {
                unsigned long arg_sz = (cmd >> 16) & 0x3FFFu;
                /* per-task core_mask u32 @ +0x38 in the 104B submit struct
                 * (hexdump-verified: 0x1/0x2/0x4 single-bit, +0x3C=0xffffffff) */
                if (arg_sz >= 0x3Cu) {
                    unsigned int sm = *((const unsigned int*)((const unsigned char*)arg + 0x38)) & 0xFu;
                    g_submitmask[sm]++;
                    g_submit_total++;
                }
                if (g_submit_dumps < 2) {
                    unsigned char* p = (unsigned char*)arg;
                    fprintf(stderr, "[shim-stats] submit#%d hexdump (%lu bytes arg):\n",
                            g_submit_dumps + 1, arg_sz);
                for (unsigned int off = 0; off < 96u; off += 16u) {
                    fprintf(stderr, "[shim-stats]   %02u:", off);
                    for (unsigned int k = 0; k < 16u; k++) fprintf(stderr, " %02x", p[off + k]);
                    fprintf(stderr, "\n");
                }
                g_submit_dumps++;
                }
            }
        }
    }
    if (getenv("RKNN_SHIM_LOG") && arg) {
        long tid = syscall(SYS_gettid);
        unsigned int type = (cmd >> 8) & 0xFFu;
        unsigned int nr = cmd & 0xFFu;
        if (is_mem_create(cmd) && rc == 0) {
            struct rknpu_mem_create_shim* c = (struct rknpu_mem_create_shim*)arg;
            fprintf(stderr, "[shim] MEM_CREATE tid=%ld fd=%d rc=0 handle=%u flags=%u size=%lu obj=%#lx dma=%#lx sram=%lu iommu=%d mask=%u\n",
                    tid, fd, c->handle, c->flags, c->size, c->obj_addr, c->dma_addr, c->sram_size, c->iommu_domain_id, c->core_mask);
        } else if (is_mem_map(cmd)) {
            struct rknpu_mem_map_shim* m = (struct rknpu_mem_map_shim*)arg;
            fprintf(stderr, "[shim] MEM_MAP tid=%ld fd=%d rc=%d handle=%u offset=%#lx errno=%d\n", tid, fd, rc, m->handle, m->offset, errno);
        } else if (type == 0x64u && nr >= 0x40u && nr <= 0x45u) {
            fprintf(stderr, "[shim] rknpu ioctl tid=%ld nr=%#x fd=%d rc=%d\n", tid, nr - 0x40u, fd, rc);
        }
    }
    if (rc == 0 && is_mem_create(cmd) && arg) {
        struct rknpu_mem_create_shim* c = (struct rknpu_mem_create_shim*)arg;
        track_add(fd, c->obj_addr, c->dma_addr, c->handle, c->size);
    }
    return rc;
}

static void* mmap_common(void* addr, size_t length, int prot, int flags, int fd, long long offset, int dbg) {
    char fdreal[256] = "-";
    char fdpath[64];
    if (dbg && fd >= 0) {
        snprintf(fdpath, sizeof(fdpath), "/proc/self/fd/%d", fd);
        ssize_t n = readlink(fdpath, fdreal, sizeof(fdreal) - 1);
        if (n > 0) fdreal[n] = 0;
    }

    /* NPU buffer mmap on a wrong fd: librknnrt in this environment passes a
     * stale/incorrect fd for its internal NPU buffers. If the length matches
     * a tracked NPU buffer's page-rounded size and this fd is not the rknpu
     * device, redirect to the real GEM object via MEM_MAP. */
    if (g_rkfd >= 0 && fd != g_rkfd && !(flags & MAP_ANONYMOUS)) {
        struct track_entry* e = track_find_by_len(length);
        if (e) {
            void* r = mmap_via_npu(e, addr, length, prot, flags, dbg);
            if (r != MAP_FAILED) return r;
        }
    }

    void* result = real_mmap(addr, length, prot, flags, fd, (long)offset);
    if (dbg) fprintf(stderr, "[shim] mmap64(tid=%ld, fd=%d [%s], len=%#zx, prot=%#x, off=%#llx) = %p errno=%d\n", syscall(SYS_gettid), fd, fdreal, length, prot, offset, result, errno);
    if (result == MAP_FAILED) {
        struct track_entry* e = track_find(fd, (unsigned long)offset);
        if (!e && offset == 0) e = track_find_by_len(length);
        if (!e && offset != 0) e = track_find_by_len(length);
        if (dbg) fprintf(stderr, "[shim] mmap fallback track_find=%s\n", e ? "HIT" : "MISS");
        if (e) {
            result = mmap_via_npu(e, addr, length, prot, flags, dbg);
            if (dbg) fprintf(stderr, "[shim] fallback mmap = %p errno=%d\n", result, errno);
        }
    }
    return result;
}

void* mmap(void* addr, size_t length, int prot, int flags, int fd, long offset) {
    if (!real_mmap) real_mmap = (void* (*)(void*, size_t, int, int, int, long))dlsym(RTLD_NEXT, "mmap");
    void* r = mmap_common(addr, length, prot, flags, fd, offset, getenv("RKNN_SHIM_LOG") ? 1 : 0);
    (void)r;
    return r == MAP_FAILED ? MAP_FAILED : r;
}

void* mmap64(void* addr, size_t length, int prot, int flags, int fd, long offset) {
    if (!real_mmap) real_mmap = (void* (*)(void*, size_t, int, int, int, long))dlsym(RTLD_NEXT, "mmap");
    return mmap_common(addr, length, prot, flags, fd, offset, getenv("RKNN_SHIM_LOG") ? 1 : 0);
}
