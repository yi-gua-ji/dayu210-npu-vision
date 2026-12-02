/*
 * rknn_ohos_doctor - On-board environment & bridge diagnostic tool for ohos-rknnrt.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "ohos_rknnrt_bridge.h"
#include "rknn_api.h"

static double now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec * 1e-3;
}

static int cmp_double(const void* a, const void* b) {
    double da = *(const double*)a, db = *(const double*)b;
    return (da > db) - (da < db);
}

static int read_first_line(const char* path, char* buf, size_t cap) {
    FILE* f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\0') buf[i] = ' ';
        if (buf[i] == '\n' || buf[i] == '\r') { buf[i] = '\0'; break; }
    }
    return 0;
}

static void check_dev_node(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        printf("  [INFO] %-22s: not present (%s)\n", path, strerror(errno));
        return;
    }
    int r = (access(path, R_OK) == 0);
    int w = (access(path, W_OK) == 0);
    printf("  [%s] %-22s: mode=%04o major=%u minor=%u uid=%u gid=%u access=%s%s\n",
           (r && w) ? "PASS" : "WARN", path, (unsigned)(st.st_mode & 07777),
           major(st.st_rdev), minor(st.st_rdev),
           (unsigned)st.st_uid, (unsigned)st.st_gid,
           r ? "R" : "-", w ? "W" : "-");
}

int main(int argc, char** argv) {
    const char* test_model = (argc > 1) ? argv[1] : NULL;
    int warnings = 0, failures = 0;

    printf("============================================================\n");
    printf("  ohos-rknnrt doctor v%s\n", OHOS_RKNNRT_BRIDGE_VERSION);
    printf("============================================================\n");

    /* 1. System & Kernel */
    struct utsname u;
    if (uname(&u) == 0) {
        printf("[1] System  : %s %s (%s)\n", u.sysname, u.release, u.machine);
    }
    char compat[256] = {0};
    if (read_first_line("/proc/device-tree/compatible", compat, sizeof(compat)) == 0) {
        printf("    DT Compat: %s\n", compat);
    }
    printf("    Identity : uid=%u euid=%u gid=%u\n", (unsigned)getuid(), (unsigned)geteuid(), (unsigned)getgid());

    char selinux[32] = {0};
    if (read_first_line("/sys/fs/selinux/enforce", selinux, sizeof(selinux)) == 0) {
        printf("    SELinux  : %s (%s)\n", selinux, strcmp(selinux, "1") == 0 ? "Enforcing" : "Permissive");
    } else {
        printf("    SELinux  : unreadable/disabled\n");
    }

    /* 2. RKNPU Kernel Driver & Device Nodes */
    printf("[2] RKNPU Kernel & Devices:\n");
    char drv_ver[128] = {0};
    if (read_first_line("/sys/kernel/debug/rknpu/version", drv_ver, sizeof(drv_ver)) == 0) {
        printf("  [PASS] Kernel driver         : %s\n", drv_ver);
    } else {
        printf("  [INFO] /sys/kernel/debug/rknpu/version not readable (%s)\n", strerror(errno));
    }
    check_dev_node("/dev/dri/renderD129");
    check_dev_node("/dev/dri/renderD128");
    check_dev_node("/dev/rknpu");

    /* 3. memfd_create syscall check */
    printf("[3] IPC Primitives:\n");
#ifdef __NR_memfd_create
    int mfd = (int)syscall(__NR_memfd_create, "ohos_rknn_doc", 1u);
#else
    int mfd = (int)syscall(279, "ohos_rknn_doc", 1u);
#endif
    if (mfd >= 0) {
        close(mfd);
        printf("  [PASS] memfd_create          : supported\n");
    } else {
        printf("  [FAIL] memfd_create          : failed (%s)\n", strerror(errno));
        failures++;
    }

    /* 4. Bridge Worker Spawn & Ping Latency */
    printf("[4] Bridge Worker & Latency:\n");
    int32_t wpid = -1;
    double t0 = now_us();
    int prc = rknn_ohos_bridge_ping(&wpid);
    double t1 = now_us();
    if (prc != RKNN_SUCC) {
        printf("  [FAIL] Worker connect/spawn  : rc=%d\n", prc);
        printf("         Hint: ensure rknn_runtime/{ld-linux-aarch64.so.1,libc.so.6,...,rknn_worker,librknnrt.so}\n");
        printf("               sits next to librknnrt.so, or set RKNN_OHOS_RUNTIME_DIR / RKNN_OHOS_SOCKET.\n");
        failures++;
    } else {
        printf("  [PASS] Worker ready          : pid=%d cold_start=%.2f ms\n", wpid, (t1 - t0) / 1000.0);

        ohos_rknn_bridge_info_t info;
        if (rknn_ohos_bridge_get_info(&info) == RKNN_SUCC) {
            printf("  [INFO] Mode                  : %s\n", info.is_daemon_mode ? "Daemon Socket" : "Embedded Auto-Spawn");
            printf("  [INFO] Runtime dir           : %s\n", info.runtime_dir);
            printf("  [INFO] Real librknnrt        : %s\n", info.rknn_lib_path);
            printf("  [INFO] Worker capabilities   : mem_sync=%u create_mem2=%u channels=%u\n",
                   info.has_mem_sync, info.has_create_mem2, info.active_channels);
        }

        double pings[200];
        int ok = 1;
        for (int i = 0; i < 200; i++) {
            double a = now_us();
            if (rknn_ohos_bridge_ping(&wpid) != RKNN_SUCC) { ok = 0; break; }
            double b = now_us();
            pings[i] = b - a;
        }
        if (ok) {
            qsort(pings, 200, sizeof(double), cmp_double);
            double sum = 0;
            for (int i = 0; i < 200; i++) sum += pings[i];
            printf("  [PASS] IPC ping RTT (200x)   : min=%.1f us p50=%.1f us avg=%.1f us p99=%.1f us\n",
                   pings[0], pings[100], sum / 200.0, pings[198]);
        } else {
            printf("  [FAIL] IPC ping loop interrupted\n");
            failures++;
        }
    }

    /* 5. Optional Live Model Probe */
    if (test_model && failures == 0) {
        printf("[5] Live Model Probe (%s):\n", test_model);
        rknn_context ctx = 0;
        int rc = rknn_init(&ctx, (void*)test_model, 0, 0, NULL);
        if (rc != RKNN_SUCC) {
            printf("  [FAIL] rknn_init(%s) returned rc=%d\n", test_model, rc);
            failures++;
        } else {
            rknn_sdk_version ver;
            memset(&ver, 0, sizeof(ver));
            rknn_query(ctx, RKNN_QUERY_SDK_VERSION, &ver, sizeof(ver));
            printf("  [PASS] RKNN API version      : %s\n", ver.api_version);
            printf("  [PASS] RKNN Kernel driver    : %s\n", ver.drv_version);
            if (strncmp(ver.drv_version, "0.8.", 4) == 0 && strncmp(ver.api_version, "2.", 2) == 0) {
                printf("  [WARN] Driver %s with API %s: basic models work, but newer 2.x ops/features may require driver >= 0.9.6.\n",
                       ver.drv_version, ver.api_version);
                warnings++;
            }
            rknn_input_output_num io = {0, 0};
            if (rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io)) == RKNN_SUCC) {
                printf("  [PASS] Model I/O             : %u input(s), %u output(s)\n", io.n_input, io.n_output);
            }
            rknn_destroy(ctx);
        }
    }

    printf("============================================================\n");
    printf("  Summary: failures=%d warnings=%d -> %s\n",
           failures, warnings, failures == 0 ? "HEALTHY" : "CHECK_FAILED");
    printf("============================================================\n");
    return failures == 0 ? 0 : 1;
}
