# DAYU210 开发板详细参数（板上实测）

> 采集时间：2026-11-30，来源：hdc shell 读取板上 /proc、/sys、设备树，结合 RK3588 公开规格
> 实测标识：`Rockchip RK3588 TOYBRICK X10 Board`（DAYU210 即 TOYBRICK-X10 的润开鸿商用名）

## 1. 核心 SoC：Rockchip RK3588

| 项目 | 参数 | 板上实测 |
|---|---|---|
| 制程 | 8nm | - |
| CPU 架构 | big.LITTLE 8核 | ✅ 8 CPU online |
| 大核 | 4× Cortex-A76（0xd0b） | ✅ 实测存在 |
| 大核频率 | 最高 2.256 GHz | ✅ scaling_max_freq = 2256000 |
| 小核 | 4× Cortex-A55（0xd05） | ✅ 实测存在 |
| 小核频率 | 1.8 GHz | ✅ scaling_max_freq = 1800000 |
| 指令集特性 | AES/SHA/FP16/原子操作等 | ✅ aes pmull sha1 sha2 fp16 asimdhp |

## 2. NPU（本次部署目标）

| 项目 | 参数 | 板上实测 |
|---|---|---|
| 型号 | RKNN 3核 NPU | ✅ |
| 算力 | 6 TOPS @ INT8 | - |
| 内核驱动 | rknpu | ✅ **v0.9.8** |
| 设备节点 | /dev/rknpu → /dev/dri/renderD129 | ✅ 权限 0666 可读写 |
| 频率域 | 独立 thermal（npu-thermal） | ✅ |

## 3. GPU

| 项目 | 参数 | 板上实测 |
|---|---|---|
| 型号 | ARM Mali-G610 MP4 | ✅ /dev/mali0 okay |
| 频率档 | 300/400/500/600/700/800/900/1000 MHz | ✅ devfreq available |
| 调频策略 | simple_ondemand | ✅ |
| API 支持 | OpenGL ES 3.2 / Vulkan 1.2（RK3588 规格） | - |

## 4. 内存与存储

| 项目 | 参数 | 板上实测 |
|---|---|---|
| RAM | 8GB LPDDR4x | ✅ MemTotal ≈ 7.85GB（空闲 5.7GB） |
| eMMC | 64GB | ✅ 122142720 扇区 × 512B ≈ 62.5GB |
| / 系统分区 | 1.9GB（用 75%） | ✅ |
| /data 用户分区 | **49GB 可用**（用 4%） | ✅ |
| 其他分区 | /vendor 240M、/sys_prod、/chip_prod 各 47M | ✅ |

## 5. 系统软件

| 项目 | 参数 |
|---|---|
| 操作系统 | **HiHopeOS 6.1.0.35**（润开鸿 OpenHarmony 标准系统发行版） |
| 内核 | Linux 6.6.101 SMP（2026-11-24 编译）aarch64 |
| 用户态 libc | musl（OpenHarmony 标准系统）—— 所以 glibc 程序不能直接跑 |
| shell | Toybox |
| SELinux | Permissive |
| 设备身份 | uid=0（root，经 hdc shell） |

## 6. 接口与外设（设备树 + 实测）

| 接口 | 参数 | 实测证据 |
|---|---|---|
| 显示 | 2× HDMI 输出（HDMI-A-1/2）、MIPI-DSI、Writeback | ✅ DRM card0 枚举；当前 fb 800×1280（DSI 屏） |
| 摄像头 | MIPI-CSI 多路（RK3588 规格） | - |
| 以太网 | 2× GbE（rk_gmac-dwmac） | ✅ eth0 在线 |
| WiFi | 支持（wlan0 + p2p0） | ✅ |
| PCIe | PCIe2.0（fe150000/160000）+ PCIe3.0（fe170000/180000/190000） | ✅ 设备树节点 |
| CAN 总线 | can0 | ✅ 工业场景接口 |
| USB | USB2.0×N + USB3.0；板上另有 CH343 USB串口（1a86:8091） | ✅ lsusb |
| 音频 | 2 个声卡（HDMI/DP 音频 + 板载 codec） | ✅ /dev/snd controlC0/C1 |
| 串口调试 | Type-C USB 转串口（CH343） | ✅ |

## 7. 温控与功耗

| 温区 | 说明 |
|---|---|
| soc-thermal / center-thermal | SoC 整体/中心 |
| bigcore0 / bigcore1 | 两个 A76 簇独立温控 |
| littlecore | A55 簇 |
| gpu / npu | GPU、NPU 独立温控 |
| 当前实测 | 全部约 **29.6°C**（室温待机） |

## 8. 对模型部署的影响（结合本次任务）

1. **NPU 3 核可用**：ohos-rknnrt 支持 `rknn_set_core_mask` 三核并行，YOLO 类模型可 3 线程池化（README 实测 3 倍吞吐）
2. **RKNPU 驱动 v0.9.8**：较新，动态 shape / 多核特性支持良好
3. **/data 49GB 空闲**：模型随便放
4. **musl libc**：Linux(glibc) 预编译 demo 不能直接跑 —— 必须用 ohos-rknnrt 这类桥接方案（正在部署）
5. **8GB 内存**：yolov8n(4MB)/seg(13MB)/mobilenet(4MB) 内存占用充裕
6. RK3588 无 DVPP 类硬编解码直接喂 NPU，图像预处理走 CPU（4×A76 2.256GHz 足够 640×640 letterbox）

## 参考链接

- 润开鸿 DAYU210 产品页（hihope.org）
- OpenHarmony 主线 DAYU210 支持公告
- ohos-rknnrt: https://github.com/Puiching-Memory/ohos-rknnrt
