/*
 * OpenHarmony (musl) drop-in ABI-compatible librknnrt.so proxy (v0.2.0).
 * Pure C11 — links ONLY libc.so (zero libc++_shared.so / libstdc++ dependency).
 *
 * v0.2.0 Multi-Core Concurrency Architecture:
 *  - A single control socket manages worker lifecycle and OP_OPEN_CHANNEL.
 *  - Every rknn_init() / rknn_dup_context() receives its own dedicated
 *    AF_UNIX SOCK_SEQPACKET channel, memfd arena, and worker thread inside
 *    the same worker process (so rknn_dup_context weight sharing works natively
 *    while multiple contexts run concurrently across NPU cores with zero
 *    global lock contention).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ohos_rknnrt_bridge.h"
#include "protocol.h"

#define RKNN_API_EXPORT __attribute__((visibility("default")))
#define MAX_CTX_SLOTS   256

typedef struct ipc_channel {
    pthread_mutex_t lock;
    int             sock;
    uint32_t        req_id;
    uint32_t        worker_gen;
    int             shm_fd;
    void*           shm_ptr;
    size_t          shm_size;
    uint8_t*        ctrl_buf;   /* 64 KB heap buffer (safe on musl 128 KB thread stacks) */
    int             is_ctrl;
    pid_t           child_pid; /* embedded worker process, for zombie reaping */
    int             refcnt;     /* guarded by g_tbl_lock */
    char*           perf_cache; /* guarded by this->lock */
} ipc_channel_t;

typedef struct {
    rknn_context   ctx;
    ipc_channel_t* ch;
} ctx_entry_t;

/* Strict lock ordering to guarantee zero deadlocks:
 *   g_ctrl_lock -> g_tbl_lock -> ch->lock
 * Transport errors unlock ch->lock BEFORE invoking on_worker_broken(gen). */
static pthread_mutex_t g_ctrl_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_tbl_lock  = PTHREAD_MUTEX_INITIALIZER;

static ipc_channel_t* g_ctrl_chan = NULL;
static pid_t          g_worker_pid = -1;
static uint32_t       g_is_daemon = 0;
static uint32_t       g_worker_gen = 1;
static char           g_rt_dir_cached[256];
static char           g_rknn_lib_cached[256];

static ctx_entry_t    g_ctx_tbl[MAX_CTX_SLOTS];

static ipc_channel_t* channel_alloc(int sock, uint32_t gen, int is_ctrl) {
    ipc_channel_t* ch = (ipc_channel_t*)calloc(1, sizeof(ipc_channel_t));
    if (!ch) return NULL;
    ch->ctrl_buf = (uint8_t*)malloc(RKNN_IPC_MAX_PAYLOAD);
    if (!ch->ctrl_buf) {
        free(ch);
        return NULL;
    }
    pthread_mutex_init(&ch->lock, NULL);
    ch->sock = sock;
    ch->req_id = 1;
    ch->worker_gen = gen;
    ch->shm_fd = -1;
    ch->is_ctrl = is_ctrl;
    ch->refcnt = 1;
    return ch;
}

static void channel_destroy_now(ipc_channel_t* ch) {
    if (!ch) return;
    if (ch->sock >= 0) close(ch->sock);
    if (ch->shm_ptr) munmap(ch->shm_ptr, ch->shm_size);
    if (ch->shm_fd >= 0) close(ch->shm_fd);
    if (ch->child_pid > 0) {
        /* worker exits once its socket EOFs; reap without blocking */
        int st = 0;
        waitpid(ch->child_pid, &st, WNOHANG);
    }
    free(ch->perf_cache);
    free(ch->ctrl_buf);
    pthread_mutex_destroy(&ch->lock);
    free(ch);
}

static void channel_release(ipc_channel_t* ch) {
    if (!ch) return;
    int do_free = 0;
    pthread_mutex_lock(&g_tbl_lock);
    if (--ch->refcnt <= 0) do_free = 1;
    pthread_mutex_unlock(&g_tbl_lock);
    if (do_free) channel_destroy_now(ch);
}

static int concurrency_enabled(void) {
    const char* v = getenv("RKNN_OHOS_CONCURRENCY");
    if (v && v[0] == '0' && v[1] == '\0') return 0;
    return 1;
}

static void resolve_runtime_paths(char* rt_dir, size_t rt_cap, char* rknn_lib, size_t lib_cap) {
    const char* env_rt = getenv("RKNN_OHOS_RUNTIME_DIR");
    if (env_rt && env_rt[0]) {
        snprintf(rt_dir, rt_cap, "%s", env_rt);
    } else {
        Dl_info info;
        if (dladdr((void*)rknn_init, &info) && info.dli_fname && info.dli_fname[0]) {
            char tmp[PATH_MAX];
            snprintf(tmp, sizeof(tmp), "%s", info.dli_fname);
            char* slash = strrchr(tmp, '/');
            if (slash) *slash = '\0';
            else snprintf(tmp, sizeof(tmp), ".");
            snprintf(rt_dir, rt_cap, "%s/rknn_runtime", tmp);
        } else {
            snprintf(rt_dir, rt_cap, "./rknn_runtime");
        }
    }
    const char* env_lib = getenv("RKNN_OHOS_LIB");
    if (env_lib && env_lib[0]) {
        snprintf(rknn_lib, lib_cap, "%s", env_lib);
    } else {
        snprintf(rknn_lib, lib_cap, "%s/librknnrt.so", rt_dir);
    }
}

static void reset_worker_ctrl_locked(void) {
    ipc_channel_t* old_ctrl = g_ctrl_chan;
    g_ctrl_chan = NULL;
    g_worker_gen++;

    if (!g_is_daemon && g_worker_pid > 0) {
        int st = 0;
        waitpid(g_worker_pid, &st, WNOHANG);
    }
    g_worker_pid = -1;
    g_is_daemon = 0;

    /* Detach all stale context entries from table */
    ipc_channel_t* to_drop[MAX_CTX_SLOTS];
    int drop_n = 0;
    pthread_mutex_lock(&g_tbl_lock);
    for (int i = 0; i < MAX_CTX_SLOTS; i++) {
        if (g_ctx_tbl[i].ch) {
            to_drop[drop_n++] = g_ctx_tbl[i].ch;
            g_ctx_tbl[i].ctx = 0;
            g_ctx_tbl[i].ch = NULL;
        }
    }
    pthread_mutex_unlock(&g_tbl_lock);

    for (int i = 0; i < drop_n; i++) channel_release(to_drop[i]);
    if (old_ctrl) channel_release(old_ctrl);
}

static void on_worker_broken(uint32_t broken_gen) {
    pthread_mutex_lock(&g_ctrl_lock);
    if (g_ctrl_chan && g_ctrl_chan->worker_gen == broken_gen) {
        reset_worker_ctrl_locked();
    }
    pthread_mutex_unlock(&g_ctrl_lock);
}

/* Raw IPC exchange on a locked channel; returns 0 on transport success, -1 on transport error. */
static int chan_ipc_locked(ipc_channel_t* ch, uint32_t op, const void* req, uint32_t req_len,
                           int send_fd, void* resp, size_t resp_cap, uint32_t* out_resp_len,
                           int* out_status, int* out_fd) {
    if (!ch || ch->sock < 0) return -1;
    ipc_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = RKNN_IPC_MAGIC;
    hdr.op = op;
    hdr.req_id = ch->req_id++;
    hdr.payload_len = req_len;
    hdr.has_fd = (send_fd >= 0) ? 1 : 0;

    if (ipc_send_msg(ch->sock, &hdr, req, send_fd) != 0) {
        close(ch->sock);
        ch->sock = -1;
        return -1;
    }
    ipc_hdr_t rhdr;
    if (ipc_recv_msg(ch->sock, &rhdr, resp, resp_cap, out_fd) != 0) {
        close(ch->sock);
        ch->sock = -1;
        return -1;
    }
    if (rhdr.op != op || rhdr.req_id != hdr.req_id) {
        if (out_fd && *out_fd >= 0) {
            close(*out_fd);
            *out_fd = -1;
        }
        close(ch->sock);
        ch->sock = -1;
        return -1;
    }
    if (out_resp_len) *out_resp_len = rhdr.payload_len;
    if (out_status) *out_status = rhdr.status;
    return 0;
}

static int chan_ensure_shm_locked(ipc_channel_t* ch, size_t needed) {
    if (needed == 0) needed = 4096;
    if (ch->shm_ptr && ch->shm_size >= needed) return 0;

    size_t new_sz = ch->shm_size ? ch->shm_size : (4u * 1024u * 1024u);
    while (new_sz < needed) new_sz *= 2u;
    new_sz = (new_sz + 4095u) & ~4095u;

    int fd = create_anon_shm_fd("rknn_arena", new_sz);
    if (fd < 0) return -1;
    void* ptr = mmap(NULL, new_sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        return -1;
    }
    msg_shm_attach_req_t q = { (uint64_t)new_sz };
    int st = -1;
    if (chan_ipc_locked(ch, OP_SHM_ATTACH, &q, sizeof(q), fd, NULL, 0, NULL, &st, NULL) != 0 ||
        st != RKNN_SUCC) {
        munmap(ptr, new_sz);
        close(fd);
        return -1;
    }
    if (ch->shm_ptr) munmap(ch->shm_ptr, ch->shm_size);
    if (ch->shm_fd >= 0) close(ch->shm_fd);
    ch->shm_fd = fd;
    ch->shm_ptr = ptr;
    ch->shm_size = new_sz;
    return 0;
}

/* Create one dedicated worker session: either a fresh connection to the
 * daemon (which forks a new worker process per connection) or a freshly
 * forked worker process. Each session owns its own /dev/rknpu fd.
 *
 * WHY per-context isolation: legacy librknnrt + the OpenHarmony DRM render
 * node keep driver session state per device fd. Multiple rknn_contexts
 * sharing one fd corrupt each other — concurrent runs yield silently wrong
 * outputs and serialized runs hit submit timeouts. One worker process per
 * context gives every context its own fd and makes per-worker NPU core
 * binding possible.
 * Must be called with g_ctrl_lock held. */
static ipc_channel_t* create_worker_session_locked(int for_ctrl) {
    int sock = -1;
    pid_t pid = -1;
    int is_daemon = 0;

    const char* daemon_sock = getenv("RKNN_OHOS_SOCKET");
    if (daemon_sock && daemon_sock[0]) {
        sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (sock < 0) return NULL;
        tune_ipc_socket(sock);
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof(sa));
        sa.sun_family = AF_UNIX;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", daemon_sock);
        if (connect(sock, (struct sockaddr*)&sa, sizeof(sa)) != 0) {
            close(sock);
            return NULL;
        }
        is_daemon = 1;
        snprintf(g_rt_dir_cached, sizeof(g_rt_dir_cached), "daemon:%s", daemon_sock);
        g_rknn_lib_cached[0] = '\0';
    } else {
        char rt_dir[PATH_MAX], rknn_lib[PATH_MAX];
        resolve_runtime_paths(rt_dir, sizeof(rt_dir), rknn_lib, sizeof(rknn_lib));
        snprintf(g_rt_dir_cached, sizeof(g_rt_dir_cached), "%s", rt_dir);
        snprintf(g_rknn_lib_cached, sizeof(g_rknn_lib_cached), "%s", rknn_lib);

        char ld_path[PATH_MAX], worker_path[PATH_MAX];
        snprintf(ld_path, sizeof(ld_path), "%s/ld-linux-aarch64.so.1", rt_dir);
        snprintf(worker_path, sizeof(worker_path), "%s/rknn_worker", rt_dir);

        int sv[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) return NULL;
        tune_ipc_socket(sv[0]);
        tune_ipc_socket(sv[1]);

        pid_t parent_pid = getpid();
        pid = fork();
        if (pid < 0) {
            close(sv[0]);
            close(sv[1]);
            return NULL;
        }
        if (pid == 0) {
            close(sv[0]);
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != parent_pid) _exit(127);
            if (sv[1] != 3) {
                if (dup2(sv[1], 3) < 0) _exit(126);
                close(sv[1]);
            }
            int fl = fcntl(3, F_GETFD);
            if (fl >= 0) fcntl(3, F_SETFD, fl & ~FD_CLOEXEC);

            /* Inject RKNPU ioctl translation shim into the glibc worker.
             * On OpenHarmony, /dev/rknpu is a DRM render node which only
             * accepts DRM-framed ioctls, while librknnrt uses raw 'r' ioctls. */
            {
                char shim_path[PATH_MAX];
                snprintf(shim_path, sizeof(shim_path), "%s/librkioctl_shim.so", rt_dir);
                if (access(shim_path, R_OK) == 0) {
                    setenv("LD_PRELOAD", shim_path, 1);
                }
            }

            char* const argv[] = {
                ld_path,
                "--library-path", rt_dir,
                worker_path,
                "--fd", "3",
                "--rknn-lib", rknn_lib,
                NULL
            };
            execv(ld_path, argv);
            fprintf(stderr, "[ohos-rknnrt] execv(%s) failed: %s\n", ld_path, strerror(errno));
            _exit(125);
        }
        close(sv[1]);
        sock = sv[0];
        is_daemon = 0;
    }

    /* ctx sessions use worker_gen=0 sentinel: a dead ctx session must never
     * trigger a global ctrl reset in on_worker_broken() */
    ipc_channel_t* ch = channel_alloc(sock, for_ctrl ? g_worker_gen : 0, for_ctrl ? 1 : 0);
    if (!ch) {
        close(sock);
        return NULL;
    }
    ch->child_pid = is_daemon ? -1 : pid;
    if (for_ctrl) {
        g_ctrl_chan = ch;
        g_worker_pid = pid;
        g_is_daemon = is_daemon;
    }

    msg_ping_resp_t pr;
    uint32_t rlen = 0;
    int st = -1;
    pthread_mutex_lock(&ch->lock);
    int rc = chan_ipc_locked(ch, OP_PING, NULL, 0, -1, &pr, sizeof(pr), &rlen, &st, NULL);
    pthread_mutex_unlock(&ch->lock);

    if (rc != 0 || st != RKNN_SUCC || pr.proto_ver != RKNN_IPC_PROTO_VER) {
        if (for_ctrl) {
            reset_worker_ctrl_locked();
        } else {
            channel_destroy_now(ch);
        }
        return NULL;
    }
    if (for_ctrl && g_worker_pid <= 0) g_worker_pid = pr.worker_pid;
    return ch;
}

/* Must be called with g_ctrl_lock held. */
static int ensure_worker_ctrl_locked(void) {
    if (g_ctrl_chan && g_ctrl_chan->sock >= 0) return 0;
    if (g_ctrl_chan) reset_worker_ctrl_locked();
    return create_worker_session_locked(1) ? 0 : -1;
}

/* Open a dedicated worker session for a new rknn_context. */
static ipc_channel_t* open_context_channel(void) {
    if (!concurrency_enabled()) {
        /* legacy escape hatch: share one worker/device fd (single-context only) */
        pthread_mutex_lock(&g_ctrl_lock);
        if (ensure_worker_ctrl_locked() != 0) {
            pthread_mutex_unlock(&g_ctrl_lock);
            return NULL;
        }
        ipc_channel_t* ctrl = g_ctrl_chan;
        pthread_mutex_lock(&g_tbl_lock);
        ctrl->refcnt++;
        pthread_mutex_unlock(&g_tbl_lock);
        pthread_mutex_unlock(&g_ctrl_lock);
        return ctrl;
    }
    pthread_mutex_lock(&g_ctrl_lock);
    ipc_channel_t* ch = create_worker_session_locked(0);
    pthread_mutex_unlock(&g_ctrl_lock);
    return ch;
}

static int register_ctx_channel(rknn_context ctx, ipc_channel_t* ch) {
    pthread_mutex_lock(&g_tbl_lock);
    for (int i = 0; i < MAX_CTX_SLOTS; i++) {
        if (g_ctx_tbl[i].ch == NULL) {
            g_ctx_tbl[i].ctx = ctx;
            g_ctx_tbl[i].ch = ch; /* transfers caller's initial ref to table */
            pthread_mutex_unlock(&g_tbl_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_tbl_lock);
    return -1;
}

/* Returns refcounted channel for ctx (or control channel if ctx==0). Caller MUST channel_release(). */
static ipc_channel_t* acquire_ctx_channel(rknn_context ctx) {
    if (ctx != 0) {
        pthread_mutex_lock(&g_tbl_lock);
        for (int i = 0; i < MAX_CTX_SLOTS; i++) {
            if (g_ctx_tbl[i].ch && g_ctx_tbl[i].ctx == ctx) {
                ipc_channel_t* ch = g_ctx_tbl[i].ch;
                ch->refcnt++;
                pthread_mutex_unlock(&g_tbl_lock);
                return ch;
            }
        }
        pthread_mutex_unlock(&g_tbl_lock);
        return NULL;
    }
    pthread_mutex_lock(&g_ctrl_lock);
    if (ensure_worker_ctrl_locked() != 0) {
        pthread_mutex_unlock(&g_ctrl_lock);
        return NULL;
    }
    ipc_channel_t* ch = g_ctrl_chan;
    pthread_mutex_lock(&g_tbl_lock);
    ch->refcnt++;
    pthread_mutex_unlock(&g_tbl_lock);
    pthread_mutex_unlock(&g_ctrl_lock);
    return ch;
}

static ipc_channel_t* detach_ctx_channel(rknn_context ctx) {
    pthread_mutex_lock(&g_tbl_lock);
    for (int i = 0; i < MAX_CTX_SLOTS; i++) {
        if (g_ctx_tbl[i].ch && g_ctx_tbl[i].ctx == ctx) {
            ipc_channel_t* ch = g_ctx_tbl[i].ch;
            g_ctx_tbl[i].ctx = 0;
            g_ctx_tbl[i].ch = NULL;
            /* transfers table's refcount to caller */
            pthread_mutex_unlock(&g_tbl_lock);
            return ch;
        }
    }
    pthread_mutex_unlock(&g_tbl_lock);
    return NULL;
}

/* Helper: run one IPC op on a refcounted channel, automatically handling broken-worker reset. */
static int channel_call(ipc_channel_t* ch, uint32_t op, const void* req, uint32_t req_len,
                        int send_fd, void* resp, size_t resp_cap, uint32_t* out_resp_len,
                        int* out_status, int* out_fd) {
    uint32_t gen = ch->worker_gen;
    pthread_mutex_lock(&ch->lock);
    int rc = chan_ipc_locked(ch, op, req, req_len, send_fd, resp, resp_cap, out_resp_len, out_status, out_fd);
    pthread_mutex_unlock(&ch->lock);
    if (rc != 0) on_worker_broken(gen);
    return rc;
}

/* ================= Bridge Diagnostics & Helper API ================= */

RKNN_API_EXPORT int rknn_ohos_bridge_ping(int32_t* out_worker_pid) {
    ipc_channel_t* ctrl = acquire_ctx_channel(0);
    if (!ctrl) return RKNN_ERR_FAIL;
    msg_ping_resp_t pr;
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ctrl, OP_PING, NULL, 0, -1, &pr, sizeof(pr), &rlen, &st, NULL);
    channel_release(ctrl);
    if (rc == 0 && st == RKNN_SUCC && out_worker_pid) *out_worker_pid = pr.worker_pid;
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_ohos_bridge_get_info(ohos_rknn_bridge_info_t* out_info) {
    if (!out_info) return RKNN_ERR_PARAM_INVALID;
    memset(out_info, 0, sizeof(*out_info));
    ipc_channel_t* ctrl = acquire_ctx_channel(0);
    if (!ctrl) return RKNN_ERR_FAIL;

    msg_worker_info_resp_t wr;
    memset(&wr, 0, sizeof(wr));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ctrl, OP_GET_INFO, NULL, 0, -1, &wr, sizeof(wr), &rlen, &st, NULL);
    channel_release(ctrl);

    if (rc == 0 && st == RKNN_SUCC) {
        pthread_mutex_lock(&g_ctrl_lock);
        out_info->is_daemon_mode = g_is_daemon;
        snprintf(out_info->runtime_dir, sizeof(out_info->runtime_dir), "%s", g_rt_dir_cached);
        pthread_mutex_unlock(&g_ctrl_lock);

        out_info->worker_pid = wr.worker_pid;
        out_info->active_contexts = wr.active_contexts;
        out_info->active_mems = wr.active_mems;
        out_info->active_channels = wr.active_channels;
        out_info->has_mem_sync = wr.has_mem_sync;
        out_info->has_create_mem2 = wr.has_create_mem2;
        snprintf(out_info->rknn_lib_path, sizeof(out_info->rknn_lib_path), "%s", wr.rknn_lib_path);
    }
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT void rknn_ohos_bridge_reset(void) {
    pthread_mutex_lock(&g_ctrl_lock);
    reset_worker_ctrl_locked();
    pthread_mutex_unlock(&g_ctrl_lock);
}

static int init_common(rknn_context* context, void* model, int model_fd, uint32_t size,
                       uint32_t flag, rknn_init_extend* extend) {
    if (!context) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = open_context_channel();
    if (!ch) return RKNN_ERR_FAIL;

    msg_init_req_t q;
    memset(&q, 0, sizeof(q));
    q.model_size = size;
    q.flag = flag;
    if (extend) {
        q.has_extend = 1;
        q.extend = *extend;
    }

    int mfd = -1;
    int close_mfd = 0;
    uint32_t total_len = sizeof(q);

    pthread_mutex_lock(&ch->lock);
    if (model_fd >= 0 && size > 0) {
        /* Zero-copy init directly from caller-provided fd/memfd */
        mfd = model_fd;
        close_mfd = 0;
        memcpy(ch->ctrl_buf, &q, sizeof(q));
    } else if (size == 0) {
        if (!model) {
            pthread_mutex_unlock(&ch->lock);
            channel_release(ch);
            return RKNN_ERR_PARAM_INVALID;
        }
        const char* path = (const char*)model;
        size_t plen = strlen(path);
        if (plen == 0 || plen >= 4095) {
            pthread_mutex_unlock(&ch->lock);
            channel_release(ch);
            return RKNN_ERR_PARAM_INVALID;
        }
        q.path_len = (uint32_t)plen;
        memcpy(ch->ctrl_buf, &q, sizeof(q));
        memcpy(ch->ctrl_buf + sizeof(q), path, plen);
        total_len += (uint32_t)plen;
    } else if ((flag & RKNN_FLAG_MODEL_BUFFER_ZERO_COPY) && extend && extend->model_buffer_fd >= 0) {
        mfd = extend->model_buffer_fd;
        close_mfd = 0;
        memcpy(ch->ctrl_buf, &q, sizeof(q));
    } else {
        if (!model) {
            pthread_mutex_unlock(&ch->lock);
            channel_release(ch);
            return RKNN_ERR_PARAM_INVALID;
        }
        mfd = create_anon_shm_fd("rknn_model", size);
        if (mfd < 0) {
            pthread_mutex_unlock(&ch->lock);
            channel_release(ch);
            return RKNN_ERR_MALLOC_FAIL;
        }
        close_mfd = 1;
        void* mp = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
        if (mp == MAP_FAILED) {
            close(mfd);
            pthread_mutex_unlock(&ch->lock);
            channel_release(ch);
            return RKNN_ERR_MALLOC_FAIL;
        }
        memcpy(mp, model, size);
        munmap(mp, size);
        memcpy(ch->ctrl_buf, &q, sizeof(q));
    }

    msg_ctx_resp_t resp = { 0 };
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    uint32_t gen = ch->worker_gen;
    int rc = chan_ipc_locked(ch, OP_INIT, ch->ctrl_buf, total_len, mfd, &resp, sizeof(resp), &rlen, &st, NULL);
    pthread_mutex_unlock(&ch->lock);

    if (close_mfd && mfd >= 0) close(mfd);
    if (rc != 0) {
        on_worker_broken(gen);
        channel_release(ch);
        return RKNN_ERR_FAIL;
    }
    if (st != RKNN_SUCC) {
        channel_release(ch);
        return st;
    }
    if (register_ctx_channel(resp.ctx, ch) != 0) {
        /* Table full: clean up remote context */
        msg_ctx_req_t dq = { resp.ctx };
        channel_call(ch, OP_DESTROY, &dq, sizeof(dq), -1, NULL, 0, NULL, NULL, NULL);
        channel_release(ch);
        return RKNN_ERR_MALLOC_FAIL;
    }
    *context = resp.ctx;
    return RKNN_SUCC;
}

RKNN_API_EXPORT int rknn_ohos_bridge_init_from_fd(rknn_context* context, int model_fd, uint32_t size,
                                                  uint32_t flag, rknn_init_extend* extend) {
    if (model_fd < 0 || size == 0) return RKNN_ERR_PARAM_INVALID;
    return init_common(context, NULL, model_fd, size, flag, extend);
}

/* ================= Standard RKNN C API (23 functions) ================= */

RKNN_API_EXPORT int rknn_init(rknn_context* context, void* model, uint32_t size,
                              uint32_t flag, rknn_init_extend* extend) {
    return init_common(context, model, -1, size, flag, extend);
}

RKNN_API_EXPORT int rknn_dup_context(rknn_context* context_in, rknn_context* context_out) {
    if (!context_in || !context_out) return RKNN_ERR_PARAM_INVALID;
    /* Weight sharing requires the duplicate to live in the SAME worker process
     * as its source context (acquire the source session, never spawn a new
     * one — the new process would not know the source context). */
    ipc_channel_t* ch = acquire_ctx_channel(*context_in);
    if (!ch) return RKNN_ERR_CTX_INVALID;

    msg_ctx_req_t q = { *context_in };
    msg_ctx_resp_t resp = { 0 };
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_DUP_CONTEXT, &q, sizeof(q), -1, &resp, sizeof(resp), &rlen, &st, NULL);
    if (rc != 0 || st != RKNN_SUCC) {
        channel_release(ch);
        return (rc == 0) ? st : RKNN_ERR_FAIL;
    }
    if (register_ctx_channel(resp.ctx, ch) != 0) {
        msg_ctx_req_t dq = { resp.ctx };
        channel_call(ch, OP_DESTROY, &dq, sizeof(dq), -1, NULL, 0, NULL, NULL, NULL);
        channel_release(ch);
        return RKNN_ERR_MALLOC_FAIL;
    }
    *context_out = resp.ctx;
    return RKNN_SUCC;
}

RKNN_API_EXPORT int rknn_destroy(rknn_context context) {
    ipc_channel_t* ch = detach_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    msg_ctx_req_t q = { context };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_DESTROY, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_query(rknn_context context, rknn_query_cmd cmd, void* info, uint32_t size) {
    if (!info || size == 0) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;

    if (cmd == RKNN_QUERY_PERF_DETAIL) {
        if (size < sizeof(rknn_perf_detail)) {
            channel_release(ch);
            return RKNN_ERR_PARAM_INVALID;
        }
        msg_ctx_req_t q = { context };
        msg_perf_detail_resp_t resp;
        memset(&resp, 0, sizeof(resp));
        uint32_t rlen = 0;
        int st = RKNN_ERR_FAIL;
        int pfd = -1;
        uint32_t gen = ch->worker_gen;
        pthread_mutex_lock(&ch->lock);
        int rc = chan_ipc_locked(ch, OP_QUERY_PERF_DETAIL, &q, sizeof(q), -1,
                                 &resp, sizeof(resp), &rlen, &st, &pfd);
        if (rc == 0 && st == RKNN_SUCC && resp.use_reply_fd && pfd >= 0 && resp.data_len > 0) {
            char* copy = (char*)malloc((size_t)resp.data_len + 1u);
            void* mp = mmap(NULL, (size_t)resp.data_len, PROT_READ, MAP_SHARED, pfd, 0);
            if (copy && mp != MAP_FAILED) {
                memcpy(copy, mp, (size_t)resp.data_len);
                copy[resp.data_len] = '\0';
                free(ch->perf_cache);
                ch->perf_cache = copy;
                rknn_perf_detail* out = (rknn_perf_detail*)info;
                out->perf_data = ch->perf_cache;
                out->data_len = resp.data_len;
            } else {
                free(copy);
                st = RKNN_ERR_MALLOC_FAIL;
            }
            if (mp != MAP_FAILED) munmap(mp, (size_t)resp.data_len);
        }
        pthread_mutex_unlock(&ch->lock);
        if (pfd >= 0) close(pfd);
        if (rc != 0) on_worker_broken(gen);
        channel_release(ch);
        return (rc == 0) ? st : RKNN_ERR_FAIL;
    }

    if (sizeof(msg_query_req_t) + size > RKNN_IPC_MAX_PAYLOAD) {
        channel_release(ch);
        return RKNN_ERR_PARAM_INVALID;
    }
    msg_query_req_t q = { context, (uint32_t)cmd, size };
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    uint32_t gen = ch->worker_gen;
    pthread_mutex_lock(&ch->lock);
    memcpy(ch->ctrl_buf, &q, sizeof(q));
    memcpy(ch->ctrl_buf + sizeof(q), info, size);
    int rc = chan_ipc_locked(ch, OP_QUERY, ch->ctrl_buf, (uint32_t)(sizeof(q) + size), -1,
                             info, size, &rlen, &st, NULL);
    pthread_mutex_unlock(&ch->lock);
    if (rc != 0) on_worker_broken(gen);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_set_core_mask(rknn_context context, rknn_core_mask core_mask) {
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    msg_ctx_u32_req_t q = { context, (uint32_t)core_mask };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_SET_CORE_MASK, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_set_batch_core_num(rknn_context context, int core_num) {
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    msg_ctx_u32_req_t q = { context, (uint32_t)core_num };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_SET_BATCH_CORE_NUM, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_inputs_set(rknn_context context, uint32_t n_inputs, rknn_input inputs[]) {
    if (!inputs || n_inputs == 0 || n_inputs > RKNN_IPC_MAX_IO) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;

    size_t total = 0;
    for (uint32_t i = 0; i < n_inputs; i++) {
        total = (total + 63u) & ~63u;
        total += inputs[i].size;
    }

    uint32_t gen = ch->worker_gen;
    pthread_mutex_lock(&ch->lock);
    if (chan_ensure_shm_locked(ch, total) != 0) {
        pthread_mutex_unlock(&ch->lock);
        on_worker_broken(gen);
        channel_release(ch);
        return RKNN_ERR_MALLOC_FAIL;
    }
    msg_inputs_set_req_t q;
    memset(&q, 0, sizeof(q));
    q.ctx = context;
    q.n_inputs = n_inputs;
    size_t off = 0;
    for (uint32_t i = 0; i < n_inputs; i++) {
        off = (off + 63u) & ~63u;
        if (inputs[i].buf && inputs[i].size > 0) {
            memcpy((uint8_t*)ch->shm_ptr + off, inputs[i].buf, inputs[i].size);
        }
        q.inputs[i].index = inputs[i].index;
        q.inputs[i].size = inputs[i].size;
        q.inputs[i].pass_through = inputs[i].pass_through;
        q.inputs[i].type = (uint32_t)inputs[i].type;
        q.inputs[i].fmt = (uint32_t)inputs[i].fmt;
        q.inputs[i].shm_offset = off;
        off += inputs[i].size;
    }
    int st = RKNN_ERR_FAIL;
    int rc = chan_ipc_locked(ch, OP_INPUTS_SET, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    pthread_mutex_unlock(&ch->lock);
    if (rc != 0) on_worker_broken(gen);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_run(rknn_context context, rknn_run_extend* extend) {
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    msg_run_req_t q;
    memset(&q, 0, sizeof(q));
    q.ctx = context;
    if (extend) {
        q.has_extend = 1;
        q.extend = *extend;
    }
    msg_run_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_RUN, &q, sizeof(q), -1, &resp, sizeof(resp), &rlen, &st, NULL);
    channel_release(ch);
    if (rc == 0 && extend) *extend = resp.extend;
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_wait(rknn_context context, rknn_run_extend* extend) {
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    msg_run_req_t q;
    memset(&q, 0, sizeof(q));
    q.ctx = context;
    if (extend) {
        q.has_extend = 1;
        q.extend = *extend;
    }
    msg_run_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_WAIT, &q, sizeof(q), -1, &resp, sizeof(resp), &rlen, &st, NULL);
    channel_release(ch);
    if (rc == 0 && extend) *extend = resp.extend;
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_outputs_get(rknn_context context, uint32_t n_outputs,
                                     rknn_output outputs[], rknn_output_extend* extend) {
    if (!outputs || n_outputs == 0 || n_outputs > RKNN_IPC_MAX_IO) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;

    size_t prealloc_total = 0;
    int all_prealloc = 1;
    for (uint32_t i = 0; i < n_outputs; i++) {
        if (outputs[i].is_prealloc && outputs[i].buf && outputs[i].size > 0) {
            prealloc_total = (prealloc_total + 63u) & ~63u;
            prealloc_total += outputs[i].size;
        } else {
            all_prealloc = 0;
        }
    }

    uint32_t gen = ch->worker_gen;
    pthread_mutex_lock(&ch->lock);
    if (chan_ensure_shm_locked(ch, all_prealloc ? prealloc_total : (4u * 1024u * 1024u)) != 0) {
        pthread_mutex_unlock(&ch->lock);
        on_worker_broken(gen);
        channel_release(ch);
        return RKNN_ERR_MALLOC_FAIL;
    }

    msg_outputs_get_req_t q;
    memset(&q, 0, sizeof(q));
    q.ctx = context;
    q.n_outputs = n_outputs;
    if (extend) {
        q.has_extend = 1;
        q.extend = *extend;
    }
    size_t off = 0;
    for (uint32_t i = 0; i < n_outputs; i++) {
        q.outputs[i].want_float = outputs[i].want_float;
        q.outputs[i].is_prealloc = outputs[i].is_prealloc;
        q.outputs[i].index = outputs[i].index;
        q.outputs[i].prealloc_size = outputs[i].is_prealloc ? outputs[i].size : 0;
        if (all_prealloc) {
            off = (off + 63u) & ~63u;
            q.outputs[i].shm_offset = off;
            off += outputs[i].size;
        }
    }

    msg_outputs_get_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int reply_fd = -1;
    int rc = chan_ipc_locked(ch, OP_OUTPUTS_GET, &q, sizeof(q), -1,
                             &resp, sizeof(resp), &rlen, &st, &reply_fd);
    if (rc == 0 && st == RKNN_SUCC) {
        void* src_base = ch->shm_ptr;
        void* reply_map = NULL;
        if (resp.use_reply_fd && reply_fd >= 0) {
            reply_map = mmap(NULL, (size_t)resp.reply_fd_size, PROT_READ, MAP_SHARED, reply_fd, 0);
            if (reply_map == MAP_FAILED) {
                reply_map = NULL;
                st = RKNN_ERR_MALLOC_FAIL;
            } else {
                src_base = reply_map;
            }
        }
        if (st == RKNN_SUCC) {
            for (uint32_t i = 0; i < n_outputs; i++) {
                uint32_t sz = resp.sizes[i];
                if (outputs[i].is_prealloc) {
                    if (outputs[i].buf && sz > 0) {
                        uint32_t cpy = sz < outputs[i].size ? sz : outputs[i].size;
                        memcpy(outputs[i].buf, (uint8_t*)src_base + resp.offsets[i], cpy);
                    }
                    outputs[i].size = sz;
                } else {
                    void* b = sz > 0 ? malloc(sz) : NULL;
                    if (sz > 0 && !b) {
                        st = RKNN_ERR_MALLOC_FAIL;
                        break;
                    }
                    if (b) memcpy(b, (uint8_t*)src_base + resp.offsets[i], sz);
                    outputs[i].buf = b;
                    outputs[i].size = sz;
                }
            }
            if (extend) *extend = resp.extend;
        }
        if (reply_map) munmap(reply_map, (size_t)resp.reply_fd_size);
    }
    pthread_mutex_unlock(&ch->lock);
    if (reply_fd >= 0) close(reply_fd);
    if (rc != 0) on_worker_broken(gen);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_outputs_release(rknn_context context, uint32_t n_outputs, rknn_output outputs[]) {
    (void)context;
    if (!outputs) return RKNN_ERR_PARAM_INVALID;
    for (uint32_t i = 0; i < n_outputs; i++) {
        if (!outputs[i].is_prealloc && outputs[i].buf) {
            free(outputs[i].buf);
            outputs[i].buf = NULL;
        }
    }
    return RKNN_SUCC;
}

/* ================= Zero-Copy DMA-BUF Memory APIs ================= */

typedef struct {
    uint64_t worker_handle;
    int      owns_mmap;
    int      owns_fd;
    int      dev_fd;   /* rknpu render-node fd backing the GEM mmap, -1 if none */
} proxy_mem_meta_t;

/* RKNPU GEM dmabufs on the OHOS kernel do not implement dma_buf mmap (EINVAL).
 * CPU access goes through the render node: PRIME_FD_TO_HANDLE -> MEM_MAP ->
 * mmap(dev_fd, offset) — same recipe librknnrt uses internally (see shim). */
#define DRM_IOCTL_PRIME_FD_TO_HANDLE 0xC00C642Eul /* _IOWR('d', 0x2e, 12) */
#define RKNPU_MEM_MAP_CMD_PROXY      0xC0106443ul /* _IOWR('d', 0x43, 16) */
struct drm_prime_handle_shim { int fd; unsigned int flags; unsigned int handle; };
struct rknpu_mem_map_shim_proxy { unsigned int handle; unsigned int reserved; unsigned long offset; };

static int npu_find_render_node(char* path, size_t pathsz) {
    static const char* cands[] = { "/dev/dri/renderD129", "/dev/dri/renderD128",
                                   "/dev/dri/renderD130", "/dev/dri/card0" };
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        int fd = open(cands[i], O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            close(fd);
            snprintf(path, pathsz, "%s", cands[i]);
            return 0;
        }
    }
    return -1;
}

static int npu_import_dmabuf_map(int dmabuf_fd, size_t map_len, void** out_vaddr, int* out_devfd) {
    char devpath[64];
    if (npu_find_render_node(devpath, sizeof(devpath)) != 0) return -1;
    int devfd = open(devpath, O_RDWR | O_CLOEXEC);
    if (devfd < 0) return -1;

    struct drm_prime_handle_shim ph;
    memset(&ph, 0, sizeof(ph));
    ph.fd = dmabuf_fd;
    if (ioctl(devfd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) != 0) {
        fprintf(stderr, "[ohos-rknnrt] PRIME_FD_TO_HANDLE(%s, dmabuf=%d) failed: %s\n",
                devpath, dmabuf_fd, strerror(errno));
        close(devfd);
        return -1;
    }

    struct rknpu_mem_map_shim_proxy mm;
    memset(&mm, 0, sizeof(mm));
    mm.handle = ph.handle;
    if (ioctl(devfd, RKNPU_MEM_MAP_CMD_PROXY, &mm) != 0) {
        fprintf(stderr, "[ohos-rknnrt] MEM_MAP(handle=%u) on %s failed: %s\n",
                ph.handle, devpath, strerror(errno));
        close(devfd);
        return -1;
    }

    void* vaddr = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, devfd, (long)mm.offset);
    if (vaddr == MAP_FAILED) {
        fprintf(stderr, "[ohos-rknnrt] mmap(%s, len=%zu, off=%#lx) failed: %s\n",
                devpath, map_len, mm.offset, strerror(errno));
        close(devfd);
        return -1;
    }
    fprintf(stderr, "[ohos-rknnrt] dmabuf %d imported via %s (handle=%u, off=%#lx)\n",
            dmabuf_fd, devpath, ph.handle, mm.offset);
    *out_vaddr = vaddr;
    *out_devfd = devfd;
    return 0;
}

static rknn_tensor_mem* create_mem_inside(rknn_context ctx, uint64_t size, uint64_t alloc_flags, uint32_t is_mem2) {
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return NULL;

    msg_create_mem_req_t q = { ctx, size, alloc_flags, is_mem2, 0 };
    msg_create_mem_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int dmabuf_fd = -1;
    int rc = channel_call(ch, OP_CREATE_MEM, &q, sizeof(q), -1,
                          &resp, sizeof(resp), &rlen, &st, &dmabuf_fd);
    if (rc != 0 || st != RKNN_SUCC || dmabuf_fd < 0) {
        if (dmabuf_fd >= 0) close(dmabuf_fd);
        channel_release(ch);
        return NULL;
    }

    size_t map_len = (size_t)resp.size;
    /* P4 diagnostics: identify what SCM_RIGHTS actually delivered */
    {
        char lnk[128] = "-";
        char p[64];
        snprintf(p, sizeof(p), "/proc/self/fd/%d", dmabuf_fd);
        ssize_t n = readlink(p, lnk, sizeof(lnk) - 1);
        if (n > 0) lnk[n] = 0;
        struct stat st;
        int same = -1;
        if (fstat(dmabuf_fd, &st) == 0 && resp.fd_ino) {
            same = ((uint32_t)st.st_dev == resp.fd_dev && (uint32_t)st.st_ino == resp.fd_ino);
        }
        fprintf(stderr, "[proxy] create_mem resp.size=%llu resp.off=%d fd=%d link=%s fd_identity=%s (dev=%u ino=%u)\n",
                (unsigned long long)resp.size, resp.offset, dmabuf_fd, lnk,
                same < 0 ? "?" : (same ? "MATCH" : "MISMATCH"),
                (unsigned)st.st_dev, (unsigned)st.st_ino);
    }
    /* map at the TRUE offset reported by the worker — the runtime's memfd
     * arena sub-allocations sit deep inside the fd, not at offset 0 */
    void* vaddr = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, dmabuf_fd, resp.offset);
    if (getenv("RKNN_WORKER_ZCDBG") && vaddr != MAP_FAILED) {
        struct stat st_now;
        fstat(dmabuf_fd, &st_now);
        FILE* f = fopen("/proc/self/maps", "r");
        if (f) {
            char line[512];
            unsigned long va = (unsigned long)vaddr;
            while (fgets(line, sizeof(line), f)) {
                unsigned long lo, hi;
                if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && va >= lo && va < hi) {
                    fprintf(stderr, "[proxy] post-mmap fd=%d(ino=%u) maps@va: %s",
                            dmabuf_fd, (unsigned)st_now.st_ino, line);
                    break;
                }
            }
            fclose(f);
        }
    }
    int dev_fd = -1;
    if (vaddr == MAP_FAILED) {
        /* RKNPU GEM dmabufs don't implement dma_buf mmap on OHOS kernels —
         * import through the render node (PRIME_FD_TO_HANDLE + MEM_MAP). */
        if (npu_import_dmabuf_map(dmabuf_fd, map_len, &vaddr, &dev_fd) != 0) {
            fprintf(stderr, "[ohos-rknnrt] mmap(dmabuf fd=%d len=%zu) failed: %s\n",
                    dmabuf_fd, map_len, strerror(errno));
            close(dmabuf_fd);
            msg_mem_handle_req_t dq = { ctx, resp.mem_handle };
            channel_call(ch, OP_DESTROY_MEM, &dq, sizeof(dq), -1, NULL, 0, NULL, NULL, NULL);
            channel_release(ch);
            return NULL;
        }
    }
    channel_release(ch);

    rknn_tensor_mem* m = (rknn_tensor_mem*)calloc(1, sizeof(rknn_tensor_mem));
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)calloc(1, sizeof(proxy_mem_meta_t));
    if (!m || !meta) {
        free(m);
        free(meta);
        munmap(vaddr, map_len);
        close(dmabuf_fd);
        return NULL;
    }
    meta->worker_handle = resp.mem_handle;
    meta->owns_mmap = 1;
    meta->owns_fd = 1;
    meta->dev_fd = dev_fd;

    m->virt_addr = vaddr; /* map base; offset kept in m->offset for destroy math */
    m->phys_addr = resp.phys_addr;
    m->fd = dmabuf_fd;
    m->offset = resp.offset;
    m->size = resp.size;
    m->flags = resp.flags;
    m->priv_data = meta;
    return m;
}

RKNN_API_EXPORT rknn_tensor_mem* rknn_create_mem(rknn_context ctx, uint32_t size) {
    return create_mem_inside(ctx, size, 0, 0);
}

RKNN_API_EXPORT rknn_tensor_mem* rknn_create_mem2(rknn_context ctx, uint64_t size, uint64_t alloc_flags) {
    return create_mem_inside(ctx, size, alloc_flags, 1);
}

RKNN_API_EXPORT rknn_tensor_mem* rknn_create_mem_from_fd(rknn_context ctx, int32_t fd,
                                                         void* virt_addr, uint32_t size, int32_t offset) {
    if (fd < 0 || size == 0) return NULL;
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return NULL;

    msg_create_mem_fd_req_t q = { ctx, size, offset };
    msg_create_mem_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_CREATE_MEM_FROM_FD, &q, sizeof(q), fd,
                          &resp, sizeof(resp), &rlen, &st, NULL);
    channel_release(ch);
    if (rc != 0 || st != RKNN_SUCC) return NULL;

    rknn_tensor_mem* m = (rknn_tensor_mem*)calloc(1, sizeof(rknn_tensor_mem));
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)calloc(1, sizeof(proxy_mem_meta_t));
    if (!m || !meta) {
        free(m);
        free(meta);
        return NULL;
    }
    meta->worker_handle = resp.mem_handle;
    meta->owns_mmap = 0;
    meta->owns_fd = 0;

    m->virt_addr = virt_addr;
    m->phys_addr = resp.phys_addr;
    m->fd = fd;
    m->offset = offset;
    m->size = size;
    m->flags = resp.flags;
    m->priv_data = meta;
    return m;
}

RKNN_API_EXPORT rknn_tensor_mem* rknn_create_mem_from_phys(rknn_context ctx, uint64_t phys_addr,
                                                           void* virt_addr, uint32_t size) {
    if (size == 0) return NULL;
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return NULL;

    msg_create_mem_phys_req_t q = { ctx, phys_addr, size, 0 };
    msg_create_mem_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_CREATE_MEM_FROM_PHYS, &q, sizeof(q), -1,
                          &resp, sizeof(resp), &rlen, &st, NULL);
    channel_release(ch);
    if (rc != 0 || st != RKNN_SUCC) return NULL;

    rknn_tensor_mem* m = (rknn_tensor_mem*)calloc(1, sizeof(rknn_tensor_mem));
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)calloc(1, sizeof(proxy_mem_meta_t));
    if (!m || !meta) {
        free(m);
        free(meta);
        return NULL;
    }
    meta->worker_handle = resp.mem_handle;
    meta->owns_mmap = 0;
    meta->owns_fd = 0;

    m->virt_addr = virt_addr;
    m->phys_addr = phys_addr;
    m->fd = -1;
    m->offset = 0;
    m->size = size;
    m->flags = resp.flags;
    m->priv_data = meta;
    return m;
}

RKNN_API_EXPORT rknn_tensor_mem* rknn_create_mem_from_mb_blk(rknn_context ctx, void* mb_blk, int32_t offset) {
    (void)ctx;
    (void)mb_blk;
    (void)offset;
    fprintf(stderr, "[ohos-rknnrt] rknn_create_mem_from_mb_blk is unsupported across process boundary; "
                    "export DMA-BUF fd and use rknn_create_mem_from_fd instead.\n");
    return NULL;
}

RKNN_API_EXPORT int rknn_destroy_mem(rknn_context ctx, rknn_tensor_mem* mem) {
    if (!mem || !mem->priv_data) return RKNN_ERR_PARAM_INVALID;
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)mem->priv_data;
    uint64_t handle = meta->worker_handle;
    if (meta->owns_mmap && mem->virt_addr) {
        void* base = (uint8_t*)mem->virt_addr - mem->offset;
        munmap(base, (size_t)mem->size + (size_t)mem->offset);
    }
    if (meta->owns_fd && mem->fd >= 0) close(mem->fd);
    if (meta->dev_fd >= 0) close(meta->dev_fd);
    free(meta);
    free(mem);

    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) ch = acquire_ctx_channel(0);
    if (!ch) return RKNN_ERR_FAIL;
    msg_mem_handle_req_t q = { ctx, handle };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_DESTROY_MEM, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

static int set_single_mem_common(uint32_t op, rknn_context ctx, rknn_tensor_mem* mem) {
    if (!mem || !mem->priv_data) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)mem->priv_data;
    msg_mem_handle_req_t q = { ctx, meta->worker_handle };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, op, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_set_weight_mem(rknn_context ctx, rknn_tensor_mem* mem) {
    return set_single_mem_common(OP_SET_WEIGHT_MEM, ctx, mem);
}

RKNN_API_EXPORT int rknn_set_internal_mem(rknn_context ctx, rknn_tensor_mem* mem) {
    return set_single_mem_common(OP_SET_INTERNAL_MEM, ctx, mem);
}

RKNN_API_EXPORT int rknn_set_io_mem(rknn_context ctx, rknn_tensor_mem* mem, rknn_tensor_attr* attr) {
    if (!mem || !mem->priv_data || !attr) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)mem->priv_data;
    msg_set_io_mem_req_t q;
    q.ctx = ctx;
    q.mem_handle = meta->worker_handle;
    q.attr = *attr;
    msg_set_io_mem_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    uint32_t rlen = 0;
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_SET_IO_MEM, &q, sizeof(q), -1, &resp, sizeof(resp), &rlen, &st, NULL);
    channel_release(ch);
    if (rc == 0 && st == RKNN_SUCC && rlen == sizeof(resp)) *attr = resp.attr;
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_set_input_shape(rknn_context ctx, rknn_tensor_attr* attr) {
    if (!attr) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    msg_set_input_shape_req_t q = { ctx, *attr };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_SET_INPUT_SHAPE, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

RKNN_API_EXPORT int rknn_set_input_shapes(rknn_context ctx, uint32_t n_inputs, rknn_tensor_attr attr[]) {
    if (!attr || n_inputs == 0 || n_inputs > RKNN_IPC_MAX_IO) return RKNN_ERR_PARAM_INVALID;
    uint32_t len = (uint32_t)(sizeof(ctx) + sizeof(n_inputs) + n_inputs * sizeof(rknn_tensor_attr));
    if (len > RKNN_IPC_MAX_PAYLOAD) return RKNN_ERR_PARAM_INVALID;
    ipc_channel_t* ch = acquire_ctx_channel(ctx);
    if (!ch) return RKNN_ERR_CTX_INVALID;

    uint32_t gen = ch->worker_gen;
    pthread_mutex_lock(&ch->lock);
    memcpy(ch->ctrl_buf, &ctx, sizeof(ctx));
    memcpy(ch->ctrl_buf + sizeof(ctx), &n_inputs, sizeof(n_inputs));
    memcpy(ch->ctrl_buf + sizeof(ctx) + sizeof(n_inputs), attr, n_inputs * sizeof(rknn_tensor_attr));
    int st = RKNN_ERR_FAIL;
    int rc = chan_ipc_locked(ch, OP_SET_INPUT_SHAPES, ch->ctrl_buf, len, -1, NULL, 0, NULL, &st, NULL);
    pthread_mutex_unlock(&ch->lock);
    if (rc != 0) on_worker_broken(gen);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}

/* DMA_BUF_IOCTL_SYNC = _IOW('b', 0, struct dma_buf_sync{u64 flags}) */
#define DMA_BUF_SYNC_IOCTL       0x40086200ul
#define DMA_BUF_SYNC_READ        0x2u
#define DMA_BUF_SYNC_WRITE       0x4u
#define DMA_BUF_SYNC_START       0x0u
#define DMA_BUF_SYNC_END         0x1u
struct dma_buf_sync_shim { uint64_t flags; };

RKNN_API_EXPORT int rknn_mem_sync(rknn_context context, rknn_tensor_mem* mem, rknn_mem_sync_mode mode) {
    if (!mem || !mem->priv_data) return RKNN_ERR_PARAM_INVALID;
    /* Cache maintenance MUST happen in the process whose CPU mapping carries
     * the dirty/fresh lines — forwarding sync to the worker only maintains
     * the worker's VA alias and leaves proxy-side writes invisible (the ZC
     * all-zeros-input bug). Do it locally on the dmabuf fd; kernel-side
     * dma-buf sync flushes by physical address so all aliases cohere. */
    if (mem->fd >= 0) {
        struct dma_buf_sync_shim s;
        if (mode & RKNN_MEMORY_SYNC_TO_DEVICE) {
            s.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE; /* clean */
            if (ioctl(mem->fd, DMA_BUF_SYNC_IOCTL, &s) != 0 &&
                getenv("RKNN_WORKER_ZCDBG"))
                fprintf(stderr, "[proxy] DMA_BUF_SYNC(clean) fd=%d failed: %s\n",
                        mem->fd, strerror(errno));
        }
        if (mode & RKNN_MEMORY_SYNC_FROM_DEVICE) {
            s.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ; /* invalidate */
            if (ioctl(mem->fd, DMA_BUF_SYNC_IOCTL, &s) != 0 &&
                getenv("RKNN_WORKER_ZCDBG"))
                fprintf(stderr, "[proxy] DMA_BUF_SYNC(inval) fd=%d failed: %s\n",
                        mem->fd, strerror(errno));
        }
    }
    ipc_channel_t* ch = acquire_ctx_channel(context);
    if (!ch) return RKNN_ERR_CTX_INVALID;
    proxy_mem_meta_t* meta = (proxy_mem_meta_t*)mem->priv_data;
    if (getenv("RKNN_WORKER_ZCDBG") && mem->virt_addr && mem->size >= 8) {
        unsigned char* p = (unsigned char*)mem->virt_addr;
        fprintf(stderr, "[proxy] mem_sync mode=%u va=%p readback: %02x %02x %02x %02x %02x %02x %02x %02x\n",
                (unsigned)mode, p, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
        /* verify which file actually backs this va in THIS process */
        FILE* f = fopen("/proc/self/maps", "r");
        if (f) {
            char line[512];
            unsigned long va = (unsigned long)p & ~4095ul;
            while (fgets(line, sizeof(line), f)) {
                unsigned long lo, hi;
                if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && va >= lo && va < hi) {
                    fprintf(stderr, "[proxy]   maps@va: %s", line);
                    break;
                }
            }
            fclose(f);
        }
    }
    msg_mem_sync_req_t q = { context, meta->worker_handle, (uint32_t)mode, 0 };
    int st = RKNN_ERR_FAIL;
    int rc = channel_call(ch, OP_MEM_SYNC, &q, sizeof(q), -1, NULL, 0, NULL, &st, NULL);
    channel_release(ch);
    return (rc == 0) ? st : RKNN_ERR_FAIL;
}
