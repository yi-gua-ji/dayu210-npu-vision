/*
 * Internal IPC protocol shared by OHOS (musl) proxy and Linux (glibc) worker.
 * v0.2.0: adds OP_OPEN_CHANNEL for lock-free per-context parallel NPU execution.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef OHOS_RKNN_PROTOCOL_H
#define OHOS_RKNN_PROTOCOL_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include "rknn_api.h"

#define RKNN_IPC_MAGIC       0x524B4E4Eu /* "RKNN" */
#define RKNN_IPC_PROTO_VER   2u
#define RKNN_IPC_MAX_PAYLOAD 65536u
#define RKNN_IPC_MAX_IO      64u
#define RKNN_IPC_SOCKBUF     262144

enum rknn_ipc_op {
    OP_PING                = 1,
    OP_GET_INFO            = 2,
    OP_SHM_ATTACH          = 3,
    OP_OPEN_CHANNEL        = 4,  /* send socketpair fd -> spawn dedicated worker thread */
    OP_INIT                = 5,
    OP_DUP_CONTEXT         = 6,
    OP_DESTROY             = 7,
    OP_QUERY               = 8,
    OP_QUERY_PERF_DETAIL   = 9,
    OP_SET_CORE_MASK       = 10,
    OP_SET_BATCH_CORE_NUM  = 11,
    OP_INPUTS_SET          = 12,
    OP_RUN                 = 13,
    OP_WAIT                = 14,
    OP_OUTPUTS_GET         = 15,
    OP_CREATE_MEM          = 16,
    OP_CREATE_MEM_FROM_FD  = 17,
    OP_CREATE_MEM_FROM_PHYS= 18,
    OP_DESTROY_MEM         = 19,
    OP_SET_WEIGHT_MEM      = 20,
    OP_SET_INTERNAL_MEM    = 21,
    OP_SET_IO_MEM          = 22,
    OP_MEM_SYNC            = 23,
    OP_SET_INPUT_SHAPE     = 24,
    OP_SET_INPUT_SHAPES    = 25,
};

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t op;
    uint32_t req_id;
    uint32_t payload_len;
    int32_t  status;
    int32_t  has_fd;
} ipc_hdr_t;

typedef struct {
    int32_t  worker_pid;
    uint32_t proto_ver;
} msg_ping_resp_t;

typedef struct {
    int32_t  worker_pid;
    uint32_t active_contexts;
    uint32_t active_mems;
    uint32_t active_channels;
    uint32_t has_mem_sync;
    uint32_t has_create_mem2;
    char     rknn_lib_path[256];
} msg_worker_info_resp_t;

typedef struct {
    uint64_t shm_size;
} msg_shm_attach_req_t;

typedef struct {
    uint32_t         model_size; /* 0 = path follows; >0 = memfd attached */
    uint32_t         flag;
    uint32_t         has_extend;
    uint32_t         path_len;
    rknn_init_extend extend;
} msg_init_req_t;

typedef struct {
    rknn_context ctx;
} msg_ctx_req_t;

typedef struct {
    rknn_context ctx;
} msg_ctx_resp_t;

typedef struct {
    rknn_context ctx;
    uint32_t     cmd;
    uint32_t     info_size;
} msg_query_req_t;

typedef struct {
    uint64_t data_len;
    uint32_t use_reply_fd;
    uint32_t reserved;
} msg_perf_detail_resp_t;

typedef struct {
    rknn_context ctx;
    uint32_t     value;
} msg_ctx_u32_req_t;

typedef struct {
    uint32_t index;
    uint32_t size;
    uint8_t  pass_through;
    uint8_t  pad[3];
    uint32_t type;
    uint32_t fmt;
    uint64_t shm_offset;
} wire_rknn_input_t;

typedef struct {
    rknn_context      ctx;
    uint32_t          n_inputs;
    uint32_t          reserved;
    wire_rknn_input_t inputs[RKNN_IPC_MAX_IO];
} msg_inputs_set_req_t;

typedef struct {
    rknn_context    ctx;
    uint32_t        has_extend;
    uint32_t        reserved;
    rknn_run_extend extend;
} msg_run_req_t;

typedef struct {
    rknn_run_extend extend;
} msg_run_resp_t;

typedef struct {
    uint8_t  want_float;
    uint8_t  is_prealloc;
    uint8_t  pad[2];
    uint32_t index;
    uint32_t prealloc_size;
    uint32_t reserved;
    uint64_t shm_offset;
} wire_rknn_output_req_t;

typedef struct {
    rknn_context           ctx;
    uint32_t               n_outputs;
    uint32_t               has_extend;
    rknn_output_extend     extend;
    wire_rknn_output_req_t outputs[RKNN_IPC_MAX_IO];
} msg_outputs_get_req_t;

typedef struct {
    uint32_t           n_outputs;
    uint32_t           use_reply_fd;
    uint64_t           reply_fd_size;
    rknn_output_extend extend;
    uint32_t           sizes[RKNN_IPC_MAX_IO];
    uint64_t           offsets[RKNN_IPC_MAX_IO];
} msg_outputs_get_resp_t;

typedef struct {
    rknn_context ctx;
    uint64_t     size;
    uint64_t     alloc_flags;
    uint32_t     is_mem2;
    uint32_t     reserved;
} msg_create_mem_req_t;

typedef struct {
    rknn_context ctx;
    uint32_t     size;
    int32_t      offset;
} msg_create_mem_fd_req_t;

typedef struct {
    rknn_context ctx;
    uint64_t     phys_addr;
    uint32_t     size;
    uint32_t     reserved;
} msg_create_mem_phys_req_t;

typedef struct {
    uint64_t mem_handle;
    uint64_t phys_addr;
    int32_t  offset;
    uint32_t size;
    uint32_t flags;
    int32_t  worker_fd_valid;
    uint32_t fd_dev;   /* fstat st_dev of the sent fd (identity check) */
    uint32_t fd_ino;   /* fstat st_ino low 32 bits (identity check) */
} msg_create_mem_resp_t;

typedef struct {
    rknn_context ctx;
    uint64_t     mem_handle;
} msg_mem_handle_req_t;

typedef struct {
    rknn_context     ctx;
    uint64_t         mem_handle;
    rknn_tensor_attr attr;
} msg_set_io_mem_req_t;

typedef struct {
    rknn_tensor_attr attr;
} msg_set_io_mem_resp_t;

typedef struct {
    rknn_context ctx;
    uint64_t     mem_handle;
    uint32_t     mode;
    uint32_t     reserved;
} msg_mem_sync_req_t;

typedef struct {
    rknn_context     ctx;
    rknn_tensor_attr attr;
} msg_set_input_shape_req_t;

static inline int create_anon_shm_fd(const char* name, size_t size) {
#ifdef __NR_memfd_create
    int fd = (int)syscall(__NR_memfd_create, name, 1u /* MFD_CLOEXEC */);
#else
    int fd = (int)syscall(279 /* aarch64 SYS_memfd_create */, name, 1u);
#endif
    if (fd < 0) return -1;
    if (size > 0 && ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static inline void tune_ipc_socket(int fd) {
    int sz = RKNN_IPC_SOCKBUF;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz));
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz));
}

static inline int ipc_send_msg(int sock, const ipc_hdr_t* hdr, const void* payload, int fd_to_send) {
    struct iovec iov[2];
    size_t iov_cnt = 1;
    iov[0].iov_base = (void*)hdr;
    iov[0].iov_len = sizeof(*hdr);
    if (payload && hdr->payload_len > 0) {
        iov[1].iov_base = (void*)payload;
        iov[1].iov_len = hdr->payload_len;
        iov_cnt = 2;
    }
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = iov;
    msg.msg_iovlen = iov_cnt;

    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } u;
    if (fd_to_send >= 0) {
        memset(&u, 0, sizeof(u));
        msg.msg_control = u.buf;
        msg.msg_controllen = sizeof(u.buf);
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cmsg), &fd_to_send, sizeof(int));
    }
    for (;;) {
        ssize_t n = sendmsg(sock, &msg, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        return ((size_t)n == sizeof(*hdr) + hdr->payload_len) ? 0 : -1;
    }
}

static inline int ipc_recv_msg(int sock, ipc_hdr_t* hdr, void* payload_buf, size_t payload_cap, int* out_fd) {
    if (out_fd) *out_fd = -1;
    struct iovec iov[2];
    iov[0].iov_base = hdr;
    iov[0].iov_len = sizeof(*hdr);
    iov[1].iov_base = payload_buf;
    iov[1].iov_len = payload_cap;

    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } u;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = iov;
    msg.msg_iovlen = (payload_buf && payload_cap > 0) ? 2 : 1;
    msg.msg_control = u.buf;
    msg.msg_controllen = sizeof(u.buf);

    for (;;) {
        ssize_t n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        if ((size_t)n < sizeof(*hdr)) return -1;
        if (hdr->magic != RKNN_IPC_MAGIC) return -1;
        if ((size_t)n != sizeof(*hdr) + hdr->payload_len) return -1;

        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        if (cmsg && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
            cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int rfd = -1;
            memcpy(&rfd, CMSG_DATA(cmsg), sizeof(int));
            if (out_fd) {
                *out_fd = rfd;
            } else if (rfd >= 0) {
                close(rfd);
            }
        }
        return 0;
    }
}

#endif /* OHOS_RKNN_PROTOCOL_H */
