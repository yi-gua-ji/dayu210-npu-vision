# DAYU210 (RK3588) NPU 视觉推理实战

在润和 DAYU210（RK3588, OpenHarmony 5.1）开发板上完成的端侧视觉推理全栈实战：
从 RKNPU 驱动适配、性能优化，到模型转换与一个可用的**五模式 NPU 视觉演示应用**（图片 + 摄像头实时）。

## 成果速览

| 能力 | 说明 | 板上实测 |
|---|---|---|
| 多核并发 | 每 context 独立 worker 进程的 daemon 架构 | 独立进程 490–562 FPS（vs 共享 fd 172 FPS） |
| 端到端流水线 | yolov8n INT8 640px：RGA→NEON→零拷贝边界→分段统计 | 6.3 → **43.2 FPS（6.8×）**，30 分钟零热节流 |
| 量化精度 | INT8 vs FP16 全量 COCO 评估 | AP 0.3059 vs 0.3099，**损失仅 -0.4pt** |
| 图片模式 | 检测/分割/分类/人脸(5点)/手部(21点) | 人脸 144ms，手部 155ms（含编解码） |
| 摄像头实时 | XComponent 预览 + Canvas 叠加层 | NPU 推理 **8ms/帧**（人脸 320px） |

应用界面：`app/RknnVision`（ArkTS UI + NAPI + C++ 推理管线）。

## 仓库结构

```
app/RknnVision/       HAP 应用（ArkTS 页面 + NAPI + vision_core 推理管线）
ohos-rknnrt-main/     魔改的 ohos-rknnrt runtime fork（proxy/worker/daemon 架构）
                      排除构建产物与闭源 librknnrt.so（构建时按 fetch_runtime.sh 获取）
demo/                 最早的 C 单文件推理 demo（detect/seg/cls）
scripts/              构建/签名/部署/PC 模拟器验证脚本
docs/                 实战日志、参数速查、项目报告、方案、bench 工具源码
rga_test/             RGA 硬件加速验证
```

### app/RknnVision 关键代码

- `entry/src/main/cpp/vision_core.cpp` — 核心推理管线：letterbox/RGA、RetinaFace
  PriorBox 解码（variances 0.1/0.2）、MediaPipe 两级手部管线（2016 anchors + ROI 2.8×）、
  YOLOv8 NCHW 解码、NV21/422SP/RGBA 转 RGB、标注绘制、JPEG 编码
- `entry/src/main/cpp/app_napi.cpp` — NAPI 封装：`runVisionAsync`（图片模式，标注 JPEG 返回）、
  `runFrameAsync`（实时模式，归一化 rects/points 返回）、daemon 桥接管理
- `entry/src/main/ets/pages/Index.ets` — 图片模式 UI（选图 → 推理 → 显示标注图）
- `entry/src/main/ets/pages/Camera.ets` — 实时模式 UI（XComponent 预览 + ImageReceiver
  取帧 + Canvas 叠加层，推理节流）

### scripts 关键脚本

- `build_hap.sh` / `sign_app.sh` / `resign_profile.sh` — 免 DevEco 的命令行构建 + 签名全流程
- `start_rknn_daemon.sh` — NPU daemon（LD_PRELOAD ioctl 垫片注入）
- `sim_test_*.sh` / `sim_*.py` — PC 模拟器侧的解码正确性验证（与板上逐位比对）
- `convert_232.sh` — rknn-toolkit2 2.3.2 模型转换

## 核心踩坑（详见 docs/DAYU210部署实战日志.md）

1. **驱动不兼容**：DAYU210 的 RKNPU 是 DRM render 节点，官方 librknnrt 的字符设备 ioctl
   不匹配 → 自研 `librkioctl_shim.so` 翻译垫片（scripts/rkioctl_shim.c）
2. **多 context 破坏**：同 worker 进程内多 rknn_context 共用一个 renderD fd 必然互相破坏 →
   每 context 独立 worker 进程（daemon 每连接 fork 子进程正好匹配）
3. **HAP 沙箱**：进程不能 fork+exec（seccomp）；daemon socket 必须放在应用沙箱可挂载的
   路径；重连 bridge 会让已加载模型全部失效
4. **零拷贝不可用**：闭源 runtime 的 dmabuf 内部池跨进程不一致，绕过之（shm 预分配 outputs）
5. **ImageReceiver 交付 RGBA**：板上相机帧缓冲是 RGBA8888 而非文档中的 NV21/422SP，
   按 buffer 长度自适应转换
6. **签名 profile**：device-ids 必须包含 `bm get --udid` 的 UDID，错配报 9568423；
   sign-profile 只收 `-profileCertFile`（三级链），SDK 自带 OpenHarmonyProfileDebug.pem

## 环境

- 板子：润和 DAYU210，OpenHarmony 5.1 Release，RK3588（3×RKNPU）
- 构建机：WSL2 + 华为云镜像 OpenHarmony SDK 5.1.0 command-line-tools（免 DevEco）
- 模型转换：rknn-toolkit2 2.3.2（numpy 钉 1.26.4，tensorflow-cpu ≤2.14）
- 应用签名：OpenHarmony 公开调试证书体系（hap-sign-tool）

## 模型

应用 rawfile 需放置（gitignore 不含二进制，按 docs 中的转换脚本生成）：

| 文件 | 来源 | 输入 |
|---|---|---|
| yolov8n.rknn | ultralytics yolov8n INT8 | 640×640 |
| yolov8s-seg.rknn | yolov8s-seg INT8 | 640×640 |
| mobilenetv2.rknn | torchvision INT8 | 224×224 |
| RetinaFace.rknn | rknn_model_zoo RetinaFace-mobile320 INT8 | 320×320 |
| hand_detector_fp16.rknn | MediaPipe palm detector fp16 | 192×192 |
| hand_landmarks_fp16.rknn | MediaPipe hand landmarker fp16 | 224×224 |

## 详细文档

- [docs/项目报告.md](docs/项目报告.md) — 完整项目报告（性能优化主线）
- [docs/DAYU210部署实战日志.md](docs/DAYU210部署实战日志.md) — 逐日踩坑实录
- [docs/方案.md](docs/方案.md) — P0–P5 优化方案设计
- [docs/进度.md](docs/进度.md) — 状态与恢复清单
