/*
 * Isolated Linux (glibc) multi-threaded worker (v0.2.0).
 * Loads Rockchip's proprietary librknnrt.so and serves per-context parallel
 * channels over AF_UNIX SOCK_SEQPACKET + SCM_RIGHTS (DMA-BUF / memfd zero-copy).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "protocol.h"

typedef int (*fn_rknn_init)(rknn_context*, void*, uint32_t, uint32_t, rknn_init_extend*);
typedef int (*fn_rknn_dup_context)(rknn_context*, rknn_context*);
typedef int (*fn_rknn_destroy)(rknn_context);
typedef int (*fn_rknn_query)(rknn_context, rknn_query_cmd, void*, uint32_t);
typedef int (*fn_rknn_inputs_set)(rknn_context, uint32_t, rknn_input[]);
typedef int (*fn_rknn_set_batch_core_num)(rknn_context, int);
typedef int (*fn_rknn_set_core_mask)(rknn_context, rknn_core_mask);
typedef int (*fn_rknn_run)(rknn_context, rknn_run_extend*);
typedef int (*fn_rknn_wait)(rknn_context, rknn_run_extend*);
typedef int (*fn_rknn_outputs_get)(rknn_context, uint32_t, rknn_output[], rknn_output_extend*);
typedef int (*fn_rknn_outputs_release)(rknn_context, uint32_t, rknn_output[]);
typedef rknn_tensor_mem* (*fn_rknn_create_mem)(rknn_context, uint32_t);
typedef rknn_tensor_mem* (*fn_rknn_create_mem2)(rknn_context, uint64_t, uint64_t);
typedef rknn_tensor_mem* (*fn_rknn_create_mem_from_fd)(rknn_context, int32_t, void*, uint32_t, int32_t);
typedef rknn_tensor_mem* (*fn_rknn_create_mem_from_phys)(rknn_context, uint64_t, void*, uint32_t);
typedef int (*fn_rknn_destroy_mem)(rknn_context, rknn_tensor_mem*);
typedef int (*fn_rknn_set_weight_mem)(rknn_context, rknn_tensor_mem*);
typedef int (*fn_rknn_set_internal_mem)(rknn_context, rknn_tensor_mem*);
typedef int (*fn_rknn_set_io_mem)(rknn_context, rknn_tensor_mem*, rknn_tensor_attr*);
typedef int (*fn_rknn_mem_sync)(rknn_context, rknn_tensor_mem*, rknn_mem_sync_mode);
typedef int (*fn_rknn_set_input_shape)(rknn_context, rknn_tensor_attr*);
typedef int (*fn_rknn_set_input_shapes)(rknn_context, uint32_t, rknn_tensor_attr[]);
typedef int (*fn_custom_ops_hook)(rknn_context ctx);

typedef struct {
    void*                         handle;
    char                          lib_path[256];
    fn_rknn_init                  init;
    fn_rknn_dup_context           dup_context;
    fn_rknn_destroy               destroy;
    fn_rknn_query                 query;
    fn_rknn_inputs_set            inputs_set;
    fn_rknn_set_batch_core_num    set_batch_core_num;
    fn_rknn_set_core_mask         set_core_mask;
    fn_rknn_run                   run;
    fn_rknn_wait                  wait;
    fn_rknn_outputs_get           outputs_get;
    fn_rknn_outputs_release       outputs_release;
    fn_rknn_create_mem            create_mem;
    fn_rknn_create_mem2           create_mem2;
    fn_rknn_create_mem_from_fd    create_mem_from_fd;
    fn_rknn_create_mem_from_phys  create_mem_from_phys;
    fn_rknn_destroy_mem           destroy_mem;
    fn_rknn_set_weight_mem        set_weight_mem;
    fn_rknn_set_internal_mem      set_internal_mem;
    fn_rknn_set_io_mem            set_io_mem;
    fn_rknn_mem_sync              mem_sync;
    fn_rknn_set_input_shape       set_input_shape;
    fn_rknn_set_input_shapes      set_input_shapes;
    fn_custom_ops_hook            custom_ops_hook;
} rknn_api_tbl_t;

static rknn_api_tbl_t g_api;
static volatile sig_atomic_t g_stop = 0;

/* Fine-grained state lock ONLY for handle table & counters (NEVER held during rknn_run!) */
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;

#define MAX_MEM_SLOTS 4096
typedef struct {
    uint64_t         handle;
    rknn_context     ctx;
    rknn_tensor_mem* mem;
    int              dup_fd;
} mem_slot_t;

static mem_slot_t g_mems[MAX_MEM_SLOTS];
static uint64_t   g_next_mem_handle = 1;
static uint32_t   g_active_contexts = 0;
static uint32_t   g_active_mems = 0;
static uint32_t   g_active_channels = 0;
static int        g_zcdbg; /* RKNN_WORKER_ZCDBG=1: zero-copy content diagnostics */

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t register_mem(rknn_context ctx, rknn_tensor_mem* mem, int owned_fd) {
    uint64_t h = 0;
    pthread_mutex_lock(&g_state_lock);
    for (int i = 0; i < MAX_MEM_SLOTS; i++) {
        if (g_mems[i].mem == NULL) {
            h = g_next_mem_handle++;
            g_mems[i].handle = h;
            g_mems[i].ctx = ctx;
            g_mems[i].mem = mem;
            g_mems[i].dup_fd = owned_fd;
            g_active_mems++;
            break;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
    return h;
}

static rknn_tensor_mem* find_mem(uint64_t handle) {
    rknn_tensor_mem* res = NULL;
    pthread_mutex_lock(&g_state_lock);
    for (int i = 0; i < MAX_MEM_SLOTS; i++) {
        if (g_mems[i].mem && g_mems[i].handle == handle) {
            res = g_mems[i].mem;
            break;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
    return res;
}

static rknn_tensor_mem* detach_mem(uint64_t handle, int* out_dup_fd) {
    rknn_tensor_mem* res = NULL;
    if (out_dup_fd) *out_dup_fd = -1;
    pthread_mutex_lock(&g_state_lock);
    for (int i = 0; i < MAX_MEM_SLOTS; i++) {
        if (g_mems[i].mem && g_mems[i].handle == handle) {
            res = g_mems[i].mem;
            if (out_dup_fd) *out_dup_fd = g_mems[i].dup_fd;
            g_mems[i].mem = NULL;
            g_mems[i].handle = 0;
            g_mems[i].dup_fd = -1;
            if (g_active_mems > 0) g_active_mems--;
            break;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
    return res;
}

static int load_rknn_lib(const char* path) {
    memset(&g_api, 0, sizeof(g_api));
    snprintf(g_api.lib_path, sizeof(g_api.lib_path), "%s", path);
    g_api.handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!g_api.handle) {
        fprintf(stderr, "[rknn_worker] dlopen(%s) failed: %s\n", path, dlerror());
        return -1;
    }
#define LOAD_SYM(field, sym) do { void* _p = dlsym(g_api.handle, #sym); memcpy(&g_api.field, &_p, sizeof(_p)); } while (0)
    LOAD_SYM(init, rknn_init);
    LOAD_SYM(dup_context, rknn_dup_context);
    LOAD_SYM(destroy, rknn_destroy);
    LOAD_SYM(query, rknn_query);
    LOAD_SYM(inputs_set, rknn_inputs_set);
    LOAD_SYM(set_batch_core_num, rknn_set_batch_core_num);
    LOAD_SYM(set_core_mask, rknn_set_core_mask);
    LOAD_SYM(run, rknn_run);
    LOAD_SYM(wait, rknn_wait);
    LOAD_SYM(outputs_get, rknn_outputs_get);
    LOAD_SYM(outputs_release, rknn_outputs_release);
    LOAD_SYM(create_mem, rknn_create_mem);
    LOAD_SYM(create_mem2, rknn_create_mem2);
    LOAD_SYM(create_mem_from_fd, rknn_create_mem_from_fd);
    LOAD_SYM(create_mem_from_phys, rknn_create_mem_from_phys);
    LOAD_SYM(destroy_mem, rknn_destroy_mem);
    LOAD_SYM(set_weight_mem, rknn_set_weight_mem);
    LOAD_SYM(set_internal_mem, rknn_set_internal_mem);
    LOAD_SYM(set_io_mem, rknn_set_io_mem);
    LOAD_SYM(mem_sync, rknn_mem_sync);
    LOAD_SYM(set_input_shape, rknn_set_input_shape);
    LOAD_SYM(set_input_shapes, rknn_set_input_shapes);
#undef LOAD_SYM
    if (!g_api.init || !g_api.destroy || !g_api.query || !g_api.run) {
        fprintf(stderr, "[rknn_worker] missing required rknn symbols in %s\n", path);
        return -1;
    }
    const char* custom_lib = getenv("RKNN_OHOS_CUSTOM_OPS_LIB");
    if (custom_lib && custom_lib[0]) {
        void* ch = dlopen(custom_lib, RTLD_NOW | RTLD_LOCAL);
        if (ch) {
            void* _cp = dlsym(ch, "ohos_rknn_register_custom_ops");
            memcpy(&g_api.custom_ops_hook, &_cp, sizeof(_cp));
        } else {
            fprintf(stderr, "[rknn_worker] warning: custom ops dlopen(%s) failed: %s\n", custom_lib, dlerror());
        }
    }
    return 0;
}

static void serve_connection(int sock);

/* Provided by the LD_PRELOADed ioctl shim (weak): flush ioctl statistics
 * before process exit — the parent usually exits first and PDEATHSIG
 * (SIGKILL) bypasses destructors. */
extern void rknn_shim_stats_dump(void) __attribute__((weak));
static void flush_shim_stats(void) {
    if (rknn_shim_stats_dump) rknn_shim_stats_dump();
}

static void* channel_thread_entry(void* arg) {
    int cfd = (int)(intptr_t)arg;
    serve_connection(cfd);
    close(cfd);
    return NULL;
}

static void serve_connection(int sock) {
    tune_ipc_socket(sock);
    uint8_t* req_buf = (uint8_t*)malloc(RKNN_IPC_MAX_PAYLOAD);
    uint8_t* resp_buf = (uint8_t*)malloc(RKNN_IPC_MAX_PAYLOAD);
    if (!req_buf || !resp_buf) {
        free(req_buf);
        free(resp_buf);
        return;
    }

    pthread_mutex_lock(&g_state_lock);
    g_active_channels++;
    pthread_mutex_unlock(&g_state_lock);

    int shm_fd = -1;
    void* shm_ptr = NULL;
    size_t shm_size = 0;

    while (!g_stop) {
        ipc_hdr_t req_hdr;
        int in_fd = -1;
        if (ipc_recv_msg(sock, &req_hdr, req_buf, RKNN_IPC_MAX_PAYLOAD, &in_fd) != 0) {
            break;
        }
        ipc_hdr_t resp_hdr;
        memset(&resp_hdr, 0, sizeof(resp_hdr));
        resp_hdr.magic = RKNN_IPC_MAGIC;
        resp_hdr.op = req_hdr.op;
        resp_hdr.req_id = req_hdr.req_id;
        int out_fd = -1;

        switch (req_hdr.op) {
        case OP_PING: {
            msg_ping_resp_t r = { (int32_t)getpid(), RKNN_IPC_PROTO_VER };
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            resp_hdr.status = RKNN_SUCC;
            break;
        }
        case OP_GET_INFO: {
            msg_worker_info_resp_t r;
            memset(&r, 0, sizeof(r));
            r.worker_pid = (int32_t)getpid();
            pthread_mutex_lock(&g_state_lock);
            r.active_contexts = g_active_contexts;
            r.active_mems = g_active_mems;
            r.active_channels = g_active_channels;
            pthread_mutex_unlock(&g_state_lock);
            r.has_mem_sync = g_api.mem_sync ? 1u : 0u;
            r.has_create_mem2 = g_api.create_mem2 ? 1u : 0u;
            snprintf(r.rknn_lib_path, sizeof(r.rknn_lib_path), "%s", g_api.lib_path);
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            resp_hdr.status = RKNN_SUCC;
            break;
        }
        case OP_OPEN_CHANNEL: {
            if (in_fd < 0) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            pthread_t tid;
            if (pthread_create(&tid, NULL, channel_thread_entry, (void*)(intptr_t)in_fd) == 0) {
                pthread_detach(tid);
                in_fd = -1; /* ownership transferred to new channel thread */
                resp_hdr.status = RKNN_SUCC;
            } else {
                resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
            }
            break;
        }
        case OP_SHM_ATTACH: {
            if (req_hdr.payload_len < sizeof(msg_shm_attach_req_t) || in_fd < 0) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            msg_shm_attach_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            void* p = mmap(NULL, (size_t)q.shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, in_fd, 0);
            if (p == MAP_FAILED) {
                resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                break;
            }
            if (shm_ptr) munmap(shm_ptr, shm_size);
            if (shm_fd >= 0) close(shm_fd);
            shm_fd = in_fd;
            in_fd = -1;
            shm_ptr = p;
            shm_size = (size_t)q.shm_size;
            resp_hdr.status = RKNN_SUCC;
            break;
        }
        case OP_INIT: {
            if (req_hdr.payload_len < sizeof(msg_init_req_t)) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            msg_init_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_context ctx = 0;
            int rc = RKNN_ERR_FAIL;
            rknn_init_extend* ext = q.has_extend ? &q.extend : NULL;

            if (q.model_size == 0) {
                if (req_hdr.payload_len < sizeof(msg_init_req_t) + q.path_len || q.path_len == 0) {
                    resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                    break;
                }
                char path_buf[4096];
                size_t copy_n = q.path_len < sizeof(path_buf) - 1 ? q.path_len : sizeof(path_buf) - 1;
                memcpy(path_buf, req_buf + sizeof(msg_init_req_t), copy_n);
                path_buf[copy_n] = '\0';
                rc = g_api.init(&ctx, path_buf, 0, q.flag, ext);
            } else if ((q.flag & RKNN_FLAG_MODEL_BUFFER_ZERO_COPY) && ext && in_fd >= 0) {
                ext->model_buffer_fd = in_fd;
                rc = g_api.init(&ctx, NULL, q.model_size, q.flag, ext);
            } else {
                if (in_fd < 0) {
                    resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                    break;
                }
                void* mptr = mmap(NULL, q.model_size, PROT_READ, MAP_PRIVATE, in_fd, 0);
                if (mptr == MAP_FAILED) {
                    resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                    break;
                }
                rc = g_api.init(&ctx, mptr, q.model_size, q.flag, ext);
                munmap(mptr, q.model_size);
            }
            if (rc == RKNN_SUCC) {
                pthread_mutex_lock(&g_state_lock);
                g_active_contexts++;
                pthread_mutex_unlock(&g_state_lock);
                if (g_api.custom_ops_hook) {
                    (void)g_api.custom_ops_hook(ctx);
                }
            }
            msg_ctx_resp_t r = { ctx };
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            resp_hdr.status = rc;
            break;
        }
        case OP_DUP_CONTEXT: {
            msg_ctx_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_context out_ctx = 0;
            int rc = g_api.dup_context ? g_api.dup_context(&q.ctx, &out_ctx) : RKNN_ERR_FAIL;
            if (rc == RKNN_SUCC) {
                pthread_mutex_lock(&g_state_lock);
                g_active_contexts++;
                pthread_mutex_unlock(&g_state_lock);
            }
            msg_ctx_resp_t r = { out_ctx };
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            resp_hdr.status = rc;
            break;
        }
        case OP_DESTROY: {
            msg_ctx_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            int rc = g_api.destroy(q.ctx);
            if (rc == RKNN_SUCC) {
                pthread_mutex_lock(&g_state_lock);
                if (g_active_contexts > 0) g_active_contexts--;
                pthread_mutex_unlock(&g_state_lock);
                /* flush ioctl stats here: the client usually exits right after
                 * destroy and PDEATHSIG(SIGKILL) races the EOF cleanup path */
                flush_shim_stats();
            }
            resp_hdr.status = rc;
            break;
        }
        case OP_QUERY: {
            if (req_hdr.payload_len < sizeof(msg_query_req_t)) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            msg_query_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            if (q.info_size > RKNN_IPC_MAX_PAYLOAD ||
                req_hdr.payload_len < sizeof(msg_query_req_t) + q.info_size) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            memcpy(resp_buf, req_buf + sizeof(msg_query_req_t), q.info_size);
            resp_hdr.status = g_api.query(q.ctx, (rknn_query_cmd)q.cmd, resp_buf, q.info_size);
            resp_hdr.payload_len = q.info_size;
            break;
        }
        case OP_QUERY_PERF_DETAIL: {
            msg_ctx_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_perf_detail pd;
            memset(&pd, 0, sizeof(pd));
            int rc = g_api.query(q.ctx, RKNN_QUERY_PERF_DETAIL, &pd, sizeof(pd));
            msg_perf_detail_resp_t r;
            memset(&r, 0, sizeof(r));
            if (rc == RKNN_SUCC && pd.perf_data && pd.data_len > 0) {
                int pfd = create_anon_shm_fd("rknn_perf", (size_t)pd.data_len);
                if (pfd < 0) {
                    rc = RKNN_ERR_MALLOC_FAIL;
                } else {
                    void* pp = mmap(NULL, (size_t)pd.data_len, PROT_READ | PROT_WRITE, MAP_SHARED, pfd, 0);
                    if (pp == MAP_FAILED) {
                        close(pfd);
                        rc = RKNN_ERR_MALLOC_FAIL;
                    } else {
                        memcpy(pp, pd.perf_data, (size_t)pd.data_len);
                        munmap(pp, (size_t)pd.data_len);
                        r.data_len = pd.data_len;
                        r.use_reply_fd = 1;
                        out_fd = pfd;
                        resp_hdr.has_fd = 1;
                    }
                }
            }
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            resp_hdr.status = rc;
            break;
        }
        case OP_SET_CORE_MASK: {
            msg_ctx_u32_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            resp_hdr.status = g_api.set_core_mask ? g_api.set_core_mask(q.ctx, (rknn_core_mask)q.value) : RKNN_ERR_FAIL;
            break;
        }
        case OP_SET_BATCH_CORE_NUM: {
            msg_ctx_u32_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            resp_hdr.status = g_api.set_batch_core_num ? g_api.set_batch_core_num(q.ctx, (int)q.value) : RKNN_ERR_FAIL;
            break;
        }
        case OP_INPUTS_SET: {
            if (req_hdr.payload_len < sizeof(msg_inputs_set_req_t) || !shm_ptr) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            msg_inputs_set_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            if (q.n_inputs > RKNN_IPC_MAX_IO) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            rknn_input ins[RKNN_IPC_MAX_IO];
            memset(ins, 0, sizeof(ins));
            int ok = 1;
            for (uint32_t i = 0; i < q.n_inputs; i++) {
                if (q.inputs[i].shm_offset + q.inputs[i].size > shm_size) {
                    ok = 0;
                    break;
                }
                ins[i].index = q.inputs[i].index;
                ins[i].buf = (uint8_t*)shm_ptr + q.inputs[i].shm_offset;
                ins[i].size = q.inputs[i].size;
                ins[i].pass_through = q.inputs[i].pass_through;
                ins[i].type = (rknn_tensor_type)q.inputs[i].type;
                ins[i].fmt = (rknn_tensor_format)q.inputs[i].fmt;
            }
            resp_hdr.status = ok ? g_api.inputs_set(q.ctx, q.n_inputs, ins) : RKNN_ERR_PARAM_INVALID;
            break;
        }
        case OP_RUN: {
            msg_run_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_run_extend* ext = q.has_extend ? &q.extend : NULL;
            /* P4 ZC diagnostics: dump first bytes of every registered mem
             * for this ctx so proxy-side writes can be verified worker-side */
            if (g_zcdbg) {
                pthread_mutex_lock(&g_state_lock);
                for (int i = 0; i < MAX_MEM_SLOTS; i++) {
                    if (g_mems[i].mem && g_mems[i].ctx == q.ctx && g_mems[i].mem->virt_addr) {
                        unsigned char* p = (unsigned char*)g_mems[i].mem->virt_addr;
                        fprintf(stderr, "[worker] pre-run mem#%llu va=%p size=%llu : %02x %02x %02x %02x %02x %02x %02x %02x\n",
                                (unsigned long long)g_mems[i].handle,
                                g_mems[i].mem->virt_addr,
                                (unsigned long long)g_mems[i].mem->size,
                                p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
                        /* fresh independent mapping of the same fd — bypasses
                         * any weirdness of the runtime's internal va alias */
                        if (g_mems[i].mem->fd >= 0) {
                            void* fm = mmap(NULL, (size_t)g_mems[i].mem->size,
                                            PROT_READ, MAP_SHARED, g_mems[i].mem->fd,
                                            (off_t)g_mems[i].mem->offset);
                            if (fm != MAP_FAILED) {
                                unsigned char* q = (unsigned char*)fm;
                                fprintf(stderr, "[worker]   fresh-fdmap: %02x %02x %02x %02x %02x %02x %02x %02x\n",
                                        q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7]);
                                munmap(fm, (size_t)g_mems[i].mem->size);
                            } else {
                                fprintf(stderr, "[worker]   fresh-fdmap mmap failed errno=%d\n", errno);
                            }
                        }
                        /* decisiveness probe: write a pattern into large mems
                         * (input buffers). If the NPU output changes vs the
                         * all-zeros baseline, worker/NPU share this mapping. */
                        if (g_mems[i].mem->size >= 4096) {
                            memset(p, 0x33, 64);
                            fprintf(stderr, "[worker] probe: wrote 0x33 pattern to mem#%llu va=%p\n",
                                    (unsigned long long)g_mems[i].handle, p);
                        }
                    }
                }
                pthread_mutex_unlock(&g_state_lock);
            }
            resp_hdr.status = g_api.run(q.ctx, ext);
            msg_run_resp_t r;
            memset(&r, 0, sizeof(r));
            if (ext) r.extend = *ext;
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            break;
        }
        case OP_WAIT: {
            msg_run_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_run_extend* ext = q.has_extend ? &q.extend : NULL;
            resp_hdr.status = g_api.wait ? g_api.wait(q.ctx, ext) : RKNN_ERR_FAIL;
            msg_run_resp_t r;
            memset(&r, 0, sizeof(r));
            if (ext) r.extend = *ext;
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            break;
        }
        case OP_OUTPUTS_GET: {
            if (req_hdr.payload_len < sizeof(msg_outputs_get_req_t)) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            msg_outputs_get_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            if (q.n_outputs > RKNN_IPC_MAX_IO) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            rknn_output outs[RKNN_IPC_MAX_IO];
            memset(outs, 0, sizeof(outs));
            int all_prealloc_in_shm = (shm_ptr != NULL);
            for (uint32_t i = 0; i < q.n_outputs; i++) {
                outs[i].want_float = q.outputs[i].want_float;
                outs[i].index = q.outputs[i].index;
                if (q.outputs[i].is_prealloc && all_prealloc_in_shm &&
                    q.outputs[i].shm_offset + q.outputs[i].prealloc_size <= shm_size) {
                    outs[i].is_prealloc = 1;
                    outs[i].buf = (uint8_t*)shm_ptr + q.outputs[i].shm_offset;
                    outs[i].size = q.outputs[i].prealloc_size;
                } else {
                    all_prealloc_in_shm = 0;
                    outs[i].is_prealloc = 0;
                    outs[i].buf = NULL;
                    outs[i].size = 0;
                }
            }
            if (!all_prealloc_in_shm) {
                for (uint32_t i = 0; i < q.n_outputs; i++) {
                    outs[i].is_prealloc = 0;
                    outs[i].buf = NULL;
                    outs[i].size = 0;
                }
            }
            rknn_output_extend* ext = q.has_extend ? &q.extend : NULL;
            int rc = g_api.outputs_get(q.ctx, q.n_outputs, outs, ext);
            msg_outputs_get_resp_t r;
            memset(&r, 0, sizeof(r));
            r.n_outputs = q.n_outputs;
            if (ext) r.extend = *ext;

            if (rc == RKNN_SUCC) {
                if (all_prealloc_in_shm) {
                    r.use_reply_fd = 0;
                    for (uint32_t i = 0; i < q.n_outputs; i++) {
                        r.sizes[i] = outs[i].size;
                        r.offsets[i] = q.outputs[i].shm_offset;
                    }
                } else {
                    uint64_t total = 0;
                    for (uint32_t i = 0; i < q.n_outputs; i++) {
                        total = (total + 63u) & ~63ull;
                        r.offsets[i] = total;
                        r.sizes[i] = outs[i].size;
                        total += outs[i].size;
                    }
                    if (shm_ptr && total <= shm_size) {
                        r.use_reply_fd = 0;
                        for (uint32_t i = 0; i < q.n_outputs; i++) {
                            if (outs[i].buf && outs[i].size > 0) {
                                memcpy((uint8_t*)shm_ptr + r.offsets[i], outs[i].buf, outs[i].size);
                            }
                        }
                    } else {
                        size_t alloc_sz = total > 0 ? (size_t)total : 4096;
                        int rfd = create_anon_shm_fd("rknn_out", alloc_sz);
                        if (rfd < 0) {
                            rc = RKNN_ERR_MALLOC_FAIL;
                        } else {
                            void* rp = mmap(NULL, alloc_sz, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0);
                            if (rp == MAP_FAILED) {
                                close(rfd);
                                rc = RKNN_ERR_MALLOC_FAIL;
                            } else {
                                for (uint32_t i = 0; i < q.n_outputs; i++) {
                                    if (outs[i].buf && outs[i].size > 0) {
                                        memcpy((uint8_t*)rp + r.offsets[i], outs[i].buf, outs[i].size);
                                    }
                                }
                                munmap(rp, alloc_sz);
                                r.use_reply_fd = 1;
                                r.reply_fd_size = alloc_sz;
                                out_fd = rfd;
                                resp_hdr.has_fd = 1;
                            }
                        }
                    }
                    g_api.outputs_release(q.ctx, q.n_outputs, outs);
                }
            }
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            resp_hdr.status = rc;
            break;
        }
        case OP_CREATE_MEM: {
            msg_create_mem_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_tensor_mem* m = NULL;
            if (q.is_mem2 && g_api.create_mem2) {
                m = g_api.create_mem2(q.ctx, q.size, q.alloc_flags);
            } else if (g_api.create_mem) {
                m = g_api.create_mem(q.ctx, (uint32_t)q.size);
            }
            msg_create_mem_resp_t r;
            memset(&r, 0, sizeof(r));
            if (!m) {
                resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
            } else {
                uint64_t h = register_mem(q.ctx, m, -1);
                if (h == 0) {
                    g_api.destroy_mem(q.ctx, m);
                    resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                } else {
                    r.mem_handle = h;
                    r.phys_addr = m->phys_addr;
                    r.size = m->size;
                    r.flags = m->flags;
                    /* P4 fix: the runtime's memfd-arena sub-allocations report
                     * offset=0 while virt_addr points deep into the arena fd.
                     * Compute the TRUE file offset so the proxy maps the same
                     * region the NPU sees. Whole-buffer dmabuf allocs stay 0. */
                    {
                        off_t fsz = lseek(m->fd, 0, SEEK_END);
                        if (fsz > 0 && (uint64_t)fsz > m->size) {
                            void* base = mmap(NULL, (size_t)fsz, PROT_READ | PROT_WRITE,
                                              MAP_SHARED, m->fd, 0);
                            if (base != MAP_FAILED) {
                                if ((uint8_t*)m->virt_addr >= (uint8_t*)base &&
                                    (uint8_t*)m->virt_addr < (uint8_t*)base + fsz) {
                                    r.offset = (int32_t)((uint8_t*)m->virt_addr - (uint8_t*)base);
                                    if (g_zcdbg)
                                        fprintf(stderr, "[worker] true_off=%ld (va=%p base=%p fsz=%lld)\n",
                                                r.offset, m->virt_addr, base, (long long)fsz);
                                }
                                munmap(base, (size_t)fsz);
                            }
                        }
                    }
                    if (m->fd >= 0) {
                        r.worker_fd_valid = 1;
                        out_fd = dup(m->fd);
                        resp_hdr.has_fd = (out_fd >= 0) ? 1 : 0;
                        /* fd identity: proxy compares against its received fd */
                        {
                            struct stat st;
                            if (fstat(m->fd, &st) == 0) {
                                r.fd_dev = (uint32_t)st.st_dev;
                                r.fd_ino = (uint32_t)st.st_ino;
                            }
                        }
                        /* P4 decisive probe: does m->fd actually back
                         * m->virt_addr? Write magic at va, read via a fresh
                         * mapping of the fd at r.offset. */
                        if (g_zcdbg) {
                            unsigned char* vp = (unsigned char*)m->virt_addr;
                            vp[0] = 0xA5; vp[1] = 0x5A; vp[2] = 0xA5; vp[3] = 0x5A;
                            void* chk = mmap(NULL, (size_t)m->size, PROT_READ | PROT_WRITE,
                                             MAP_SHARED, m->fd, (off_t)r.offset);
                            if (chk != MAP_FAILED) {
                                unsigned char* cp = (unsigned char*)chk;
                                fprintf(stderr,
                                        "[worker] fd-vs-va probe: va=%02x %02x %02x %02x | fdmap@off=%d = %02x %02x %02x %02x -> %s\n",
                                        vp[0], vp[1], vp[2], vp[3], r.offset,
                                        cp[0], cp[1], cp[2], cp[3],
                                        (cp[0] == 0xA5 && cp[1] == 0x5A) ? "SAME_MEM" : "DIFFERENT_MEM");
                                munmap(chk, (size_t)m->size);
                            } else {
                                fprintf(stderr, "[worker] fd-vs-va probe: fd mmap failed errno=%d\n", errno);
                            }
                        }
                        /* P4 diagnostics: identify the buffer backing store and
                         * test CPU mappability on the worker side */
                        {
                            char lnk[128] = "-";
                            char p[64];
                            snprintf(p, sizeof(p), "/proc/self/fd/%d", m->fd);
                            ssize_t n = readlink(p, lnk, sizeof(lnk) - 1);
                            if (n > 0) lnk[n] = 0;
                            void* t = mmap(NULL, (size_t)((m->size + 4095) & ~4095ul),
                                           PROT_READ | PROT_WRITE, MAP_SHARED, m->fd, 0);
                            fprintf(stderr,
                                    "[worker] create_mem size=%llu fd=%d link=%s phys=%#llx off=%#llx flags=%#llx worker_mmap=%s errno=%d\n",
                                    (unsigned long long)m->size, m->fd, lnk,
                                    (unsigned long long)m->phys_addr,
                                    (unsigned long long)m->offset,
                                    (unsigned long long)m->flags,
                                    t == MAP_FAILED ? "FAIL" : "OK", t == MAP_FAILED ? errno : 0);
                            if (t != MAP_FAILED) munmap(t, (size_t)((m->size + 4095) & ~4095ul));
                        }
                    }
                    resp_hdr.status = RKNN_SUCC;
                }
            }
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            break;
        }
        case OP_CREATE_MEM_FROM_FD: {
            msg_create_mem_fd_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            msg_create_mem_resp_t r;
            memset(&r, 0, sizeof(r));
            if (in_fd < 0 || !g_api.create_mem_from_fd) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
            } else {
                rknn_tensor_mem* m = g_api.create_mem_from_fd(q.ctx, in_fd, NULL, q.size, q.offset);
                if (!m) {
                    resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                } else {
                    uint64_t h = register_mem(q.ctx, m, in_fd);
                    if (h == 0) {
                        g_api.destroy_mem(q.ctx, m);
                        resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                    } else {
                        in_fd = -1;
                        r.mem_handle = h;
                        r.phys_addr = m->phys_addr;
                        r.offset = m->offset;
                        r.size = m->size;
                        r.flags = m->flags;
                        resp_hdr.status = RKNN_SUCC;
                    }
                }
            }
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            break;
        }
        case OP_CREATE_MEM_FROM_PHYS: {
            msg_create_mem_phys_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            msg_create_mem_resp_t r;
            memset(&r, 0, sizeof(r));
            if (!g_api.create_mem_from_phys) {
                resp_hdr.status = RKNN_ERR_FAIL;
            } else {
                rknn_tensor_mem* m = g_api.create_mem_from_phys(q.ctx, q.phys_addr, NULL, q.size);
                if (!m) {
                    resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                } else {
                    uint64_t h = register_mem(q.ctx, m, -1);
                    if (h == 0) {
                        g_api.destroy_mem(q.ctx, m);
                        resp_hdr.status = RKNN_ERR_MALLOC_FAIL;
                    } else {
                        r.mem_handle = h;
                        r.phys_addr = m->phys_addr;
                        r.offset = m->offset;
                        r.size = m->size;
                        r.flags = m->flags;
                        resp_hdr.status = RKNN_SUCC;
                    }
                }
            }
            memcpy(resp_buf, &r, sizeof(r));
            resp_hdr.payload_len = sizeof(r);
            break;
        }
        case OP_DESTROY_MEM: {
            msg_mem_handle_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            int dup_fd = -1;
            rknn_tensor_mem* m = detach_mem(q.mem_handle, &dup_fd);
            if (!m) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
            } else {
                resp_hdr.status = g_api.destroy_mem(q.ctx, m);
                if (dup_fd >= 0) close(dup_fd);
            }
            break;
        }
        case OP_SET_WEIGHT_MEM: {
            msg_mem_handle_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_tensor_mem* m = find_mem(q.mem_handle);
            resp_hdr.status = (m && g_api.set_weight_mem) ? g_api.set_weight_mem(q.ctx, m) : RKNN_ERR_PARAM_INVALID;
            break;
        }
        case OP_SET_INTERNAL_MEM: {
            msg_mem_handle_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_tensor_mem* m = find_mem(q.mem_handle);
            resp_hdr.status = (m && g_api.set_internal_mem) ? g_api.set_internal_mem(q.ctx, m) : RKNN_ERR_PARAM_INVALID;
            break;
        }
        case OP_SET_IO_MEM: {
            msg_set_io_mem_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_tensor_mem* m = find_mem(q.mem_handle);
            if (!m || !g_api.set_io_mem) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
            } else {
                if (g_zcdbg)
                    fprintf(stderr, "[worker] set_io_mem handle=%llu va=%p fd=%d size=%llu off=%#llx phys=%#llx\n",
                            (unsigned long long)q.mem_handle, m->virt_addr, m->fd,
                            (unsigned long long)m->size,
                            (unsigned long long)m->offset,
                            (unsigned long long)m->phys_addr);
                resp_hdr.status = g_api.set_io_mem(q.ctx, m, &q.attr);
                msg_set_io_mem_resp_t r = { q.attr };
                memcpy(resp_buf, &r, sizeof(r));
                resp_hdr.payload_len = sizeof(r);
            }
            break;
        }
        case OP_MEM_SYNC: {
            msg_mem_sync_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            rknn_tensor_mem* m = find_mem(q.mem_handle);
            if (!m) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
            } else if (!g_api.mem_sync) {
                /* NOT silent success: an unsynced ZC buffer silently poisons
                 * inference results (stale cache) — make it visible. */
                if (g_zcdbg)
                    fprintf(stderr, "[worker] mem_sync MISSING for handle=%llu mode=%u\n",
                            (unsigned long long)q.mem_handle, q.mode);
                resp_hdr.status = RKNN_ERR_FAIL;
            } else {
                if (g_zcdbg)
                    fprintf(stderr, "[worker] mem_sync handle=%llu mode=%u va=%p\n",
                            (unsigned long long)q.mem_handle, q.mode, m->virt_addr);
                resp_hdr.status = g_api.mem_sync(q.ctx, m, (rknn_mem_sync_mode)q.mode);
            }
            break;
        }
        case OP_SET_INPUT_SHAPE: {
            msg_set_input_shape_req_t q;
            memcpy(&q, req_buf, sizeof(q));
            resp_hdr.status = g_api.set_input_shape ? g_api.set_input_shape(q.ctx, &q.attr) : RKNN_ERR_FAIL;
            break;
        }
        case OP_SET_INPUT_SHAPES: {
            if (req_hdr.payload_len < sizeof(rknn_context) + sizeof(uint32_t)) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            rknn_context ctx = 0;
            uint32_t n = 0;
            memcpy(&ctx, req_buf, sizeof(ctx));
            memcpy(&n, req_buf + sizeof(ctx), sizeof(n));
            if (n > RKNN_IPC_MAX_IO ||
                req_hdr.payload_len < sizeof(ctx) + sizeof(n) + n * sizeof(rknn_tensor_attr)) {
                resp_hdr.status = RKNN_ERR_PARAM_INVALID;
                break;
            }
            rknn_tensor_attr attrs[RKNN_IPC_MAX_IO];
            memcpy(attrs, req_buf + sizeof(ctx) + sizeof(n), n * sizeof(rknn_tensor_attr));
            resp_hdr.status = g_api.set_input_shapes ? g_api.set_input_shapes(ctx, n, attrs) : RKNN_ERR_FAIL;
            break;
        }
        default:
            resp_hdr.status = RKNN_ERR_FAIL;
            break;
        }

        if (in_fd >= 0) close(in_fd);
        int send_rc = ipc_send_msg(sock, &resp_hdr, resp_buf, out_fd);
        if (out_fd >= 0) close(out_fd);
        if (send_rc != 0) break;
    }

    pthread_mutex_lock(&g_state_lock);
    if (g_active_channels > 0) g_active_channels--;
    pthread_mutex_unlock(&g_state_lock);

    if (shm_ptr) munmap(shm_ptr, shm_size);
    if (shm_fd >= 0) close(shm_fd);
    free(req_buf);
    free(resp_buf);
}

int main(int argc, char** argv) {
    int fd = -1;
    const char* rknn_lib = NULL;
    const char* daemon_sock = NULL;
    unsigned int sock_mode = 0666;
    int fork_per_client = 1;
    g_zcdbg = (getenv("RKNN_WORKER_ZCDBG") != NULL);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0 && i + 1 < argc) {
            fd = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--rknn-lib") == 0 && i + 1 < argc) {
            rknn_lib = argv[++i];
        } else if (strcmp(argv[i], "--daemon") == 0 && i + 1 < argc) {
            daemon_sock = argv[++i];
        } else if (strcmp(argv[i], "--socket-mode") == 0 && i + 1 < argc) {
            sock_mode = (unsigned int)strtoul(argv[++i], NULL, 8);
        } else if (strcmp(argv[i], "--single-process") == 0) {
            fork_per_client = 0;
        }
    }
    if (!rknn_lib) {
        fprintf(stderr, "Usage: %s (--fd <N> | --daemon <sock> [--socket-mode 0666] [--single-process]) --rknn-lib <librknnrt.so>\n", argv[0]);
        return 2;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    struct sigaction sa_term;
    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = on_signal;
    sigaction(SIGINT, &sa_term, NULL);
    sigaction(SIGTERM, &sa_term, NULL);

    if (load_rknn_lib(rknn_lib) != 0) return 3;

    if (daemon_sock) {
        unlink(daemon_sock);
        int lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (lfd < 0) {
            fprintf(stderr, "[rknn_worker] socket() failed: %s\n", strerror(errno));
            return 4;
        }
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof(sa));
        sa.sun_family = AF_UNIX;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", daemon_sock);
        if (bind(lfd, (struct sockaddr*)&sa, sizeof(sa)) != 0 || listen(lfd, 16) != 0) {
            fprintf(stderr, "[rknn_worker] bind/listen(%s) failed: %s\n", daemon_sock, strerror(errno));
            close(lfd);
            return 5;
        }
        (void)chmod(daemon_sock, (mode_t)sock_mode);
        fprintf(stderr, "[rknn_worker] daemon listening on %s (mode=%04o, pid=%d, lib=%s)\n",
                daemon_sock, sock_mode, (int)getpid(), rknn_lib);

        while (!g_stop) {
            int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
            if (cfd < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (fork_per_client) {
                pid_t cp = fork();
                if (cp == 0) {
                    close(lfd);
                    serve_connection(cfd);
                    flush_shim_stats();
                    close(cfd);
                    _exit(0);
                }
                close(cfd);
            } else {
                serve_connection(cfd);
                close(cfd);
            }
        }
        close(lfd);
        unlink(daemon_sock);
    } else if (fd >= 0) {
        serve_connection(fd);
        flush_shim_stats();
        close(fd);
    } else {
        return 2;
    }
    return 0;
}
