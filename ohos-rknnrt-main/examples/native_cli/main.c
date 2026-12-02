/*
 * Minimal drop-in example: standard unmodified RKNN C API code running on OpenHarmony.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <string.h>

#include "rknn_api.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <model.rknn>\n", argv[0]);
        return 1;
    }
    rknn_context ctx = 0;
    int rc = rknn_init(&ctx, (void*)argv[1], 0, 0, NULL);
    if (rc != RKNN_SUCC) {
        fprintf(stderr, "rknn_init failed: %d\n", rc);
        return 1;
    }
    rknn_sdk_version ver;
    memset(&ver, 0, sizeof(ver));
    if (rknn_query(ctx, RKNN_QUERY_SDK_VERSION, &ver, sizeof(ver)) == RKNN_SUCC) {
        printf("RKNN API: %s\nRKNN DRV: %s\n", ver.api_version, ver.drv_version);
    }
    rknn_input_output_num io = {0, 0};
    if (rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io)) == RKNN_SUCC) {
        printf("Inputs: %u, Outputs: %u\n", io.n_input, io.n_output);
    }
    rknn_destroy(ctx);
    return 0;
}
