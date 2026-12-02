/*
 * Compile-time & runtime C ABI layout verification between OHOS (musl/clang)
 * and Linux (glibc/gcc) for all RKNN API structures.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "rknn_api.h"

#if defined(__aarch64__) || defined(__x86_64__)
_Static_assert(sizeof(rknn_context) == 8, "rknn_context must be 8 bytes on 64-bit");
_Static_assert(sizeof(rknn_input_output_num) == 8, "rknn_input_output_num size mismatch");
_Static_assert(sizeof(rknn_tensor_attr) == 376, "rknn_tensor_attr size mismatch");
_Static_assert(sizeof(rknn_input_range) == 33040, "rknn_input_range size mismatch");
_Static_assert(sizeof(rknn_perf_detail) == 16, "rknn_perf_detail size mismatch");
_Static_assert(sizeof(rknn_perf_run) == 8, "rknn_perf_run size mismatch");
_Static_assert(sizeof(rknn_sdk_version) == 512, "rknn_sdk_version size mismatch");
_Static_assert(sizeof(rknn_mem_size) == 64, "rknn_mem_size size mismatch");
_Static_assert(sizeof(rknn_custom_string) == 1024, "rknn_custom_string size mismatch");
_Static_assert(sizeof(rknn_tensor_mem) == 40, "rknn_tensor_mem size mismatch");
_Static_assert(sizeof(rknn_input) == 32, "rknn_input size mismatch");
_Static_assert(sizeof(rknn_output) == 24, "rknn_output size mismatch");
_Static_assert(sizeof(rknn_init_extend) == 136, "rknn_init_extend size mismatch");
_Static_assert(sizeof(rknn_run_extend) == 24, "rknn_run_extend size mismatch");
_Static_assert(sizeof(rknn_output_extend) == 8, "rknn_output_extend size mismatch");

/* Key field offsets */
_Static_assert(offsetof(rknn_tensor_attr, name) == 72, "rknn_tensor_attr.name offset");
_Static_assert(offsetof(rknn_tensor_attr, fmt) == 336, "rknn_tensor_attr.fmt offset");
_Static_assert(offsetof(rknn_tensor_attr, zp) == 352, "rknn_tensor_attr.zp offset");
_Static_assert(offsetof(rknn_tensor_attr, h_stride) == 372, "rknn_tensor_attr.h_stride offset");
_Static_assert(offsetof(rknn_tensor_mem, fd) == 16, "rknn_tensor_mem.fd offset");
_Static_assert(offsetof(rknn_tensor_mem, priv_data) == 32, "rknn_tensor_mem.priv_data offset");
_Static_assert(offsetof(rknn_input, buf) == 8, "rknn_input.buf offset");
_Static_assert(offsetof(rknn_output, buf) == 8, "rknn_output.buf offset");
#endif

int main(void) {
    printf("ABI_LAYOUT_OK: attr=%zu range=%zu mem=%zu input=%zu output=%zu init_ext=%zu run_ext=%zu ver=%zu\n",
           sizeof(rknn_tensor_attr), sizeof(rknn_input_range), sizeof(rknn_tensor_mem),
           sizeof(rknn_input), sizeof(rknn_output), sizeof(rknn_init_extend),
           sizeof(rknn_run_extend), sizeof(rknn_sdk_version));
    return 0;
}
