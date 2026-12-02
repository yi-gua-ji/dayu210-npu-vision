/*
 * Optional diagnostics, control, and zero-copy helpers for ohos-rknnrt bridge.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef OHOS_RKNNRT_BRIDGE_H
#define OHOS_RKNNRT_BRIDGE_H

#include <stdint.h>

#include "rknn_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OHOS_RKNNRT_BRIDGE_VERSION "0.2.0"

typedef struct {
    int32_t  worker_pid;
    uint32_t is_daemon_mode;
    uint32_t active_contexts;
    uint32_t active_mems;
    uint32_t active_channels;
    uint32_t has_mem_sync;
    uint32_t has_create_mem2;
    uint32_t reserved;
    char     runtime_dir[256];
    char     rknn_lib_path[256];
} ohos_rknn_bridge_info_t;

/* Ensure worker connection and measure round-trip ping. Returns 0 on success. */
int rknn_ohos_bridge_ping(int32_t* out_worker_pid);

/* Query bridge runtime paths, worker PID, active handles/channels, and capabilities. */
int rknn_ohos_bridge_get_info(ohos_rknn_bridge_info_t* out_info);

/* Force-close the current worker connection (re-spawns lazily on next rknn_init). */
void rknn_ohos_bridge_reset(void);

/*
 * Zero-copy model init from an existing memfd / file descriptor (avoids memcpy
 * when the caller already decrypted or loaded the .rknn bytes into a memfd).
 */
int rknn_ohos_bridge_init_from_fd(rknn_context* context, int model_fd, uint32_t size,
                                  uint32_t flag, rknn_init_extend* extend);

#ifdef __cplusplus
}
#endif

#endif /* OHOS_RKNNRT_BRIDGE_H */
