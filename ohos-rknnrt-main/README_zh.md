# ohos-rknnrt

**面向 OpenHarmony（`aarch64-linux-ohos` / `musl`）的瑞芯微 RKNN 透明兼容层：无需改业务代码、无需改系统镜像、无需 root，让 RK3588 / RK3576 / RK3568 / RK3566 鸿蒙应用直接链接 `librknnrt.so`，并以真三核并发 + DMA-BUF 零拷贝跑满 NPU。**

[English Documentation (README.md)](./README.md) · [Releases 发布页](https://github.com/Puiching-Memory/ohos-rknnrt/releases)

---

## 核心特性（v0.2.0）

- **上层零代码改动**：鸿蒙侧提供同名同 ABI 的纯 C11 代理库 `lib/librknnrt.so`（仅 **23.5 KB**，`DT_NEEDED` **只有 `libc.so`**，零 `libc++_shared.so` 冲突）。
- **多核真并发（v0.2.0 重点升级）**：每次 `rknn_init()` / `rknn_dup_context()` 自动在同一个隔离 worker 进程内开辟独立 `AF_UNIX SOCK_SEQPACKET` 通道与专属线程——**原生支持 `rknn_dup_context()` 共享权重**的同时彻底消除全局锁竞争，在 RK3588 三核 NPU 上跑出 **`1,044~1,118 FPS`（2.94×~3.17× 加速）**。
- **两级零拷贝 + 加密模型不落盘**：
  - **硬件零拷贝 API**（`rknn_create_mem` / `rknn_set_io_mem` / `rknn_mem_sync`）：经 `SCM_RIGHTS` 直接跨进程透传内核 **DMA-BUF `fd`** 并在鸿蒙侧 `mmap`，真正 0 拷贝。
  - **常规 API**（`rknn_inputs_set` / `rknn_outputs_get`）：每通道独立可复用 `memfd_create` 共享内存槽位。
  - **无盘模型加载**：`rknn_init()` 内存缓冲与 `rknn_ohos_bridge_init_from_fd()` 均走匿名 `memfd`，解密模型绝不落盘。
- **双模式部署 + DevEco Studio ArkTS 开箱即用**：
  - **嵌入式自动托管（默认）**：随宿主 `PR_SET_PDEATHSIG(SIGKILL)` 秒级回收，0 僵尸进程，支持崩杀隔离自愈。
  - **Daemon 守护模式（`RKNN_OHOS_SOCKET`）**：面向受限 HAP 沙箱；内置完整 OpenHarmony API 12 **ArkTS + N-API C++（`napi_create_async_work` 异步三核推理）**模板（[`examples/deveco_hap/`](./examples/deveco_hap/)）与 **C++17 三核 YOLOv8 推理池**（[`examples/yolov8_cpp/`](./examples/yolov8_cpp/)）。

---

## 实机测试数据（飞凌 OK3588-C · OpenHarmony 5.0.0.71 · `rknpu v0.8.8`）

### 1. RK3588 三核并发吞吐对拍（`test_multicore_bench`，`mobilenet_v1.rknn`，`librknnrt 2.3.2`）

| 测试场景（3 线程 × 100 次 = 300 次推理） | 串行对照（`CONCURRENCY=0`） | **v0.2.0 嵌入式真并发** | **v0.2.0 Daemon 真并发** | 较串行加速比 |
| --- | --- | --- | --- | --- |
| 单线程基准（`CORE_0`，100 次） | `368.8 FPS` | `355.3 FPS` | `352.5 FPS` | 1.00× |
| 3 线程独立 `rknn_init` × 3（`CORE_0/1/2`） | `258.5 FPS`（0.70×） | **`956.3 FPS`（2.69×）** | **`920.5 FPS`（2.61×）** | **3.70×** |
| 3 线程共享权重 `rknn_dup_context`（标准 API） | `258.8 FPS`（0.70×） | **`983.3 FPS`（2.77×）** | **`1,103.2 FPS`（3.13×）** | **3.80×~4.26×** |
| 3 线程共享权重 + **真零拷贝 DMA-BUF** | `289.7 FPS`（0.79×） | **`1,044.6 FPS`（2.94×）** | **`1,118.5 FPS`（3.17×）** | **3.61×~3.86×** |
| C++17 三核池示例（`rknn_yolov8_demo`，150 帧） | — | **`1,040.1 FPS`（144.2 ms）** | — | — |
| 销毁后通道 / 句柄泄漏自检 | **PASS** | **PASS（`channels=1, ctxs=0`）** | **PASS（`channels=1, ctxs=0`）** | — |

### 2. 单上下文延迟与精度对比（vs 原生 glibc 直调）

| 指标 | 原生 glibc 直调 (`1.5.2`) | 鸿蒙 Proxy (`1.5.2`) | 鸿蒙 Proxy (`2.3.2`) |
| --- | --- | --- | --- |
| 纯 IPC 往返延迟（500 次） | — | p50 `33.0 µs` | **p50 `12.0 µs`**（min `11.7 µs`） |
| 标准 API `CORE_0`（50 次平均） | `2.472 ms` (`404.6 FPS`) | **`2.537 ms` (`394.1 FPS`)**（+65 µs） | `2.647 ms` (`377.8 FPS`) |
| 单上下文三核 `CORE_0_1_2` | `3.415 ms` (`292.9 FPS`) | `3.057 ms` (`327.1 FPS`) | **`1.755 ms` (`569.9 FPS`)** |
| 真零拷贝 DMA-BUF (`create_mem` + `sync`) | `3.308 ms` (`302.3 FPS`) | `3.157 ms` (`316.7 FPS`) | **`2.361 ms` (`423.5 FPS`)** |
| 1001 维 logits vs 原生 glibc | 基准 | **`max_abs_diff = 0.0`（比特一致）** | **`max_abs_diff = 0.0`（比特一致）** |
| `SIGKILL` 故障隔离 & 自动恢复 | — | **PASS（0 残留进程）** | **PASS（0 残留进程）** |

同时已通过真实业务 **7 网络动态分辨率 AI 图像编解码库**（723 MB 加密模型包）端到端验证，零代码修改编译通过，PSNR 与 ONNX FP32 误差仅 `0.00~0.02 dB`。

---

## 快速上手

```bash
# 1. 合规拉取官方 librknnrt.so 与精简 aarch64 glibc（仓库与 Release 均不含闭源二进制）
./scripts/fetch_runtime.sh \
  --soc rk3588 \
  --rknn 2.3.2 \
  --glibc-sysroot /usr/aarch64-linux-gnu \
  --out ./runtime/rknn_runtime

# 2. 一键交叉编译与 ELF/ABI 审计
OHOS_NDK=/opt/openharmony/12/native \
GNU_CC=aarch64-linux-gnu-gcc \
RUNTIME_SRC=./runtime/rknn_runtime \
  ./scripts/build_all.sh

# 3. 上板诊断与三核并发压测
cd /data/local/tmp/ohos-rknnrt
./bin/rknn_ohos_doctor ./mobilenet_v1.rknn
./bin/test_e2e_bench ./mobilenet_v1.rknn ./dog_224x224.rgb
./bin/test_multicore_bench ./mobilenet_v1.rknn ./dog_224x224.rgb 100
```

### 内置示例工程
- [`examples/native_cli/`](./examples/native_cli/)：极简 C 语言零改动接入示例
- [`examples/yolov8_cpp/`](./examples/yolov8_cpp/)：C++17 三核 `rknn_dup_context` YOLOv8 检测池（含 letterbox + DFL/NMS）
- [`examples/deveco_hap/`](./examples/deveco_hap/)：完整 **OpenHarmony API 12 DevEco Studio ArkTS + N-API C++（`libohos_rknn_napi.so`）** 工程模板（含 `napi_create_async_work` 异步推理、`Promise.all()` 三核并发页面与 `start_rknn_daemon.sh`）

---

## 环境变量说明

| 环境变量 | 作用 |
| --- | --- |
| `RKNN_OHOS_RUNTIME_DIR` | 指定 `rknn_runtime/` 目录（默认自动定位在 `librknnrt.so` 同级目录） |
| `RKNN_OHOS_LIB` | 指定实际加载的官方 `librknnrt.so` 路径（可随时切换 1.5.2 / 1.6.0 / 2.3.2） |
| `RKNN_OHOS_SOCKET` | 连接 `rknn_worker --daemon` Unix Socket（HAP 沙箱模式） |
| `RKNN_OHOS_CONCURRENCY` | `1`（默认）：每上下文独立并发通道；`0`：退回单通道串行模式 |
| `RKNN_OHOS_CUSTOM_OPS_LIB` | 可选：加载 glibc 编译的自定义算子插件（导出 `int ohos_rknn_register_custom_ops(rknn_context)`） |

---

## 开源合规声明

- 本仓库全部源码采用 **Apache-2.0** 协议，**绝不提交或随 Release 分发**瑞芯微闭源 `.so` 与 `glibc` 二进制文件，全部由用户通过 `scripts/fetch_runtime.sh` 从官方源自行拉取。
