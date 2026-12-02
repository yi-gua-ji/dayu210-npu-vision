# ohos-rknnrt

**Drop-in ABI-compatible `librknnrt.so` for OpenHarmony (`aarch64-linux-ohos` / `musl`) on Rockchip NPU SoCs (RK3588 / RK3576 / RK3568 / RK3566).**

[中文文档 (README_zh.md)](./README_zh.md) · [Latest Release (v0.2.0)](https://github.com/Puiching-Memory/ohos-rknnrt/releases)

---

## Why This Exists

Rockchip's official NPU runtime (`librknnrt.so`) is closed-source and publicly distributed only for **Linux (`glibc` + `libstdc++`)** and **Android (`Bionic`)**. OpenHarmony Standard System uses **`musl libc` + LLVM `libc++`**, causing missing symbols (`__strdup`, `__xstat`, `__*_finite`), `pthread_mutex_t` struct layout mismatches (48 B vs 40 B), and dual C++ ABI crashes if the Linux `.so` is loaded directly.

**`ohos-rknnrt`** solves this cleanly without modifying application code, without touching the OpenHarmony system image, and without root or containers:

- **100% Drop-in C ABI**: Links as standard `-lrknnrt` (`SONAME: librknnrt.so`). Pure C11 proxy (~23.5 KB) depends **only on `libc.so`** (zero `libc++_shared.so` conflict).
- **True Multi-Core Concurrency (v0.2.0)**: Every `rknn_init()` / `rknn_dup_context()` opens a dedicated lock-free `AF_UNIX SOCK_SEQPACKET` channel + worker thread inside the same isolated worker process — enabling **weight-shared `rknn_dup_context()`** while saturating all 3 RK3588 NPU cores in parallel (**1,044–1,118 FPS**, ~3× scaling vs 1 core!).
- **Two-Level Zero-Copy IPC**:
  - **Hardware Zero-Copy (`rknn_create_mem` / `rknn_set_io_mem` / `rknn_mem_sync`)**: Passes kernel **DMA-BUF `fd`** via `SCM_RIGHTS` and `mmap`s directly in the OpenHarmony process.
  - **Standard API (`rknn_inputs_set` / `rknn_outputs_get`)**: Per-context reusable `memfd_create` shared memory arena.
  - **Disk-Free Model Loading**: `rknn_init()` in-memory buffer + `rknn_ohos_bridge_init_from_fd()` transfer decrypted `.rknn` models via anonymous `memfd` without touching disk.
- **Dual Deployment Modes + ArkTS / DevEco Studio Ready**:
  - **Embedded Auto-Spawn Mode (default)**: Lazily spawns minimal `glibc` worker (~4.9 MB) bound via `PR_SET_PDEATHSIG(SIGKILL)` (0 orphan processes) with crash isolation & recovery.
  - **Daemon Socket Mode (`RKNN_OHOS_SOCKET`)**: Serves restricted OpenHarmony HAP sandboxes; includes full API 12 **ArkTS + N-API C++ (`napi_create_async_work`)** example (`examples/deveco_hap/`) and **C++17 3-core YOLOv8 pool** (`examples/yolov8_cpp/`).

---

## Architecture (v0.2.0 Multi-Channel Per-Context Concurrency)

```text
┌─────────────────────────────────────────────────────────────────┐
│  OpenHarmony App / ArkTS N-API / C++ SDK (musl + LLVM libc++)   │
│  Links drop-in lib/librknnrt.so (~23.5 KB, pure C11, libc only) │
│    Thread 0 (ctx0/CORE_0)   Thread 1 (ctx1/CORE_1)   Thread 2   │
└───────────┬──────────────────────────┬────────────────────┬─────┘
            │ ch0 (SOCK_SEQPACKET)     │ ch1                │ ch2
            │ + DMA-BUF / memfd        │ + DMA-BUF / memfd  │ + DMA-BUF / memfd
┌───────────▼──────────────────────────▼────────────────────▼─────┐
│  Isolated glibc rknn_worker (bundled ld-linux ~4.9 MB)          │
│  Single address space => rknn_dup_context() shares NPU weights! │
│  Dedicated worker thread per channel => 0 lock contention       │
│  └── dlopen(official librknnrt.so) ──► /dev/dri/renderD129      │
└─────────────────────────────────────────────────────────────────┘
```

---

## Real-Hardware Benchmarks (Forlinx OK3588-C · OpenHarmony 5.0.0.71 · `rknpu v0.8.8`)

### 1. Multi-Core Parallel Scaling (`test_multicore_bench`, `mobilenet_v1.rknn`, `librknnrt 2.3.2`)

| Workload (300 total inferences = 3 threads × 100 iters) | Serialized (`CONCURRENCY=0`) | **v0.2.0 Embedded Parallel** | **v0.2.0 Daemon Parallel** | Speedup vs Serialized |
| --- | --- | --- | --- | --- |
| 1-Thread Baseline (`CORE_0`, 100 iters) | `368.8 FPS` | `355.3 FPS` | `352.5 FPS` | 1.00× |
| 3-Thread `rknn_init` × 3 (`CORE_0/1/2`) | `258.5 FPS` (`0.70×`) | **`956.3 FPS` (`2.69×`)** | **`920.5 FPS` (`2.61×`)** | **3.70×** |
| 3-Thread `rknn_dup_context` (Standard API, weight-shared) | `258.8 FPS` (`0.70×`) | **`983.3 FPS` (`2.77×`)** | **`1,103.2 FPS` (`3.13×`)** | **3.80×–4.26×** |
| 3-Thread `rknn_dup_context` + **Zero-Copy DMA-BUF** | `289.7 FPS` (`0.79×`) | **`1,044.6 FPS` (`2.94×`)** | **`1,118.5 FPS` (`3.17×`)** | **3.61×–3.86×** |
| C++17 3-Core Pool (`examples/yolov8_cpp`, 150 frames) | — | **`1,040.1 FPS` (`144.2 ms`)** | — | — |
| Channel / Handle Leak Check after `rknn_destroy` | **PASS** | **PASS (`channels=1, ctxs=0`)** | **PASS (`channels=1, ctxs=0`)** | — |

### 2. Single-Context Latency & Accuracy vs Native `glibc`

| Metric | Native `glibc` Direct (`1.5.2`) | `ohos-rknnrt` (`1.5.2`) | `ohos-rknnrt` (`2.3.2`) |
| --- | --- | --- | --- |
| Bare IPC ping RTT (500 iters) | — | p50 `33.0 µs` | **p50 `12.0 µs`** (min `11.7 µs`) |
| Standard API `CORE_0` (50x avg) | `2.472 ms` (`404.6 FPS`) | **`2.537 ms` (`394.1 FPS`)** (+65 µs) | `2.647 ms` (`377.8 FPS`) |
| Single-ctx `CORE_0_1_2` (20x avg) | `3.415 ms` (`292.9 FPS`) | `3.057 ms` (`327.1 FPS`) | **`1.755 ms` (`569.9 FPS`)** |
| Zero-Copy DMA-BUF (`create_mem` + `sync`) | `3.308 ms` (`302.3 FPS`) | `3.157 ms` (`316.7 FPS`) | **`2.361 ms` (`423.5 FPS`)** |
| 1001-D logits vs native `glibc` | baseline | **`max_abs_diff = 0.0` (Bit-Exact)** | **`max_abs_diff = 0.0` (Bit-Exact)** |
| `SIGKILL` crash isolation & recovery | — | **PASS** (0 orphans) | **PASS** (0 orphans) |

Also verified end-to-end with a production **7-network dynamic-shape AI image codec** (723 MB encrypted `.m` package using `RKNN_QUERY_INPUT_DYNAMIC_RANGE`, `rknn_set_input_shapes`, `RKNN_QUERY_CURRENT_OUTPUT_ATTR`, `CORE_0_1_2`) with zero SDK source changes and `0.00–0.02 dB` PSNR parity vs ONNX FP32.

---

## Quick Start

### 1. Fetch Official Runtime & Minimal `glibc` (Not Stored in Git)

```bash
./scripts/fetch_runtime.sh \
  --soc rk3588 \
  --rknn 2.3.2 \
  --glibc-sysroot /usr/aarch64-linux-gnu \
  --out ./runtime/rknn_runtime
```

### 2. Cross-Build Proxy + Worker + Doctor + Tests

```bash
OHOS_NDK=/opt/openharmony/12/native \
GNU_CC=aarch64-linux-gnu-gcc \
RUNTIME_SRC=./runtime/rknn_runtime \
  ./scripts/build_all.sh
```

### 3. Diagnose & Benchmark on OpenHarmony Board

```bash
cd /data/local/tmp/ohos-rknnrt
./bin/rknn_ohos_doctor ./mobilenet_v1.rknn
./bin/test_e2e_bench ./mobilenet_v1.rknn ./dog_224x224.rgb
./bin/test_multicore_bench ./mobilenet_v1.rknn ./dog_224x224.rgb 100
```

### 4. Examples Included
- [`examples/native_cli/`](./examples/native_cli/) — Minimal C drop-in CLI example
- [`examples/yolov8_cpp/`](./examples/yolov8_cpp/) — Multi-core C++17 YOLOv8 3-thread `rknn_dup_context` detector pool (letterbox + DFL/NMS)
- [`examples/deveco_hap/`](./examples/deveco_hap/) — Complete **OpenHarmony API 12 DevEco Studio ArkTS + N-API C++ (`libohos_rknn_napi.so`)** template with non-blocking `napi_create_async_work`, `Promise.all()` 3-core inference, and `start_rknn_daemon.sh`

---

## Configuration Environment Variables

| Variable | Description |
| --- | --- |
| `RKNN_OHOS_RUNTIME_DIR` | Override path to `rknn_runtime/` (default: `<dir of librknnrt.so>/rknn_runtime`) |
| `RKNN_OHOS_LIB` | Override path to official glibc `librknnrt.so` (switch `1.5.2` / `1.6.0` / `2.3.2` anytime) |
| `RKNN_OHOS_SOCKET` | Connect to an existing `rknn_worker --daemon` Unix socket (HAP sandbox mode) |
| `RKNN_OHOS_CONCURRENCY` | `1` (default): per-context parallel channels; `0`: legacy single-channel mode |
| `RKNN_OHOS_CUSTOM_OPS_LIB` | Optional glibc `.so` exporting `int ohos_rknn_register_custom_ops(rknn_context)` |

---

## API Coverage & Compatibility Notes

- **Supported**: All 22 IPC-translatable functions in `rknn_api.h` (`rknn_init`, `rknn_dup_context`, `rknn_destroy`, `rknn_query` including `RKNN_QUERY_PERF_DETAIL` & `RKNN_QUERY_INPUT_DYNAMIC_RANGE`, `rknn_inputs_set`, `rknn_set_core_mask`, `rknn_set_batch_core_num`, `rknn_run`, `rknn_wait`, `rknn_outputs_get`, `rknn_outputs_release`, `rknn_set_input_shape(s)`, `rknn_create_mem`/`mem2`/`from_fd`/`from_phys`, `rknn_destroy_mem`, `rknn_set_io_mem`/`weight_mem`/`internal_mem`, `rknn_mem_sync`) plus zero-copy `rknn_ohos_bridge_init_from_fd()`.
- **Special Cases**:
  - `rknn_create_mem_from_mb_blk`: Process-local Rockchip MPI handle cannot cross IPC; export DMA-BUF fd and use `rknn_create_mem_from_fd`.
  - `rknn_register_custom_ops`: Load custom ops as a glibc worker plugin via `RKNN_OHOS_CUSTOM_OPS_LIB`.
- **Kernel Driver Note**: This bridge resolves the **userspace `musl` vs `glibc` mismatch**. While basic & dynamic-shape models work with `librknnrt 2.3.2` on `rknpu v0.8.8`, newer 2.x kernel features may still require upgrading `drivers/rknpu` to `>= v0.9.6`.

---

## Licensing & Compliance

- All source code in this repository is licensed under **Apache-2.0**.
- **No proprietary Rockchip binaries or LGPL `glibc` binaries are committed to git or bundled in releases.** Fetch official runtime binaries directly via `scripts/fetch_runtime.sh`.
