# 项目总结（简历素材）

> 项目：RK3588/DAYU210 端侧 NPU 视觉推理全栈实战
> 周期：2026-11 ~ 2026-12
> 开源仓库：https://github.com/yi-gua-ji/dayu210-npu-vision
> 本文档用途：写简历时的事实底稿，所有数字均来自板上实测，可直接引用。

---

## 一句话概括

在润和 DAYU210（RK3588，OpenHarmony 5.1/6.1）开发板上，独立完成从 **NPU 内核驱动适配 → 跨进程推理运行时自研 → 模型量化与精度归因 → 端到端性能优化（6.8×）→ 可交互 HAP 应用** 的端侧视觉推理全栈工作，每个环节均有板上实测数据支撑。

## 核心数字（简历可直接引用）

| 指标 | 数字 |
|---|---|
| 端到端推理吞吐（YOLOv8n INT8 640×640） | **6.3 → 43.2 FPS（6.8×）** |
| 多核并发吞吐（MobileNetV2，3 独立进程） | **490–562 FPS**（共享 fd 方案 172 FPS，**3.2×**） |
| INT8 量化精度损失（COCO val2017 全量 5000 图） | **-0.4 pt**（AP 0.3059 vs FP16 0.3099，近乎无损） |
| NPU 单帧推理耗时（人脸 320px，实时模式） | **8 ms/帧** |
| 后处理优化（DFL+NMS 粗筛） | **57.6 → 21.7 ms（-62%）** |
| GET 阶段优化（shm 预分配 int8 直读） | **52.1 → 5.3~5.8 ms（-90%）** |
| 稳定性 | 30 分钟 11332 帧，7 温区监控，**零热节流**（全程 32-33°C） |
| 图片模式五任务板上耗时 | 人脸 144ms、手部 155ms（含编解码） |

## 技术栈

- **平台/系统**：OpenHarmony（5.1/6.1）、RK3588（3 核 RKNPU + RGA3×2 + RGA2）、Linux DRM/dma-buf/ioctl、LD_PRELOAD、AF_UNIX/SCM_RIGHTS、shm/memfd
- **推理与模型**：RKNN runtime（librknnrt 2.3.2）、rknn-toolkit2（INT8/FP16 量化）、YOLOv8（检测/分割）、MobileNetV2、RetinaFace、MediaPipe 手部两级管线、COCO mAP 评估
- **应用开发**：ArkTS（ArkUI/XComponent/ImageReceiver/Canvas）、NAPI/C++、HAP 命令行构建与签名（hap-sign-tool、profile/UDID）
- **工程化**：WSL2 交叉编译（musl/glibc aarch64）、CMake、hdc 部署、uitest UI 自动化回归、bench 分段计时与温区监控

## 主要工作（按简历叙事主线组织）

### 1. 底层：RKNPU 驱动适配（自研 ioctl 翻译垫片）

- 发现板上 RKNPU 是 **DRM render 节点**，官方闭源 librknnrt 的字符设备 ioctl 全部失效。
- 自研 `librkioctl_shim.so`（LD_PRELOAD 注入）：全量 ioctl 命令字翻译（`_IOWR('r',nr)` → DRM `'d' 0x40+nr`）、mmap 语义转换（legacy 直 mmap → 先 MEM_MAP 取 fake offset）、fd 学习与重定向。
- 定位并修复一个极隐蔽 bug：fd 学习位掩码编码错误导致设备 fd 恒为 -1，输出缓冲区误映射到 worker 内存，Top-5 全部同分；修复后与 PC 模拟器**逐位一致**。
- 用 `RKNN_SHIM_STATS` 统计模式拿到一手 ioctl 证据：解析出 NPU SUBMIT 提交结构（104B，per-task core_mask @ +0x38），实测 105 次提交全部为单核掩码（0x1/0x2/0x4，0 次 0x7），**逆向确认闭源 runtime 的多核调度机制**（任务级单核提交 + 轮转）。

### 2. 架构：自研跨进程推理运行时（ohos-rknnrt）

- 自研 proxy/worker/daemon 三层桥：应用链接 ABI 兼容的 proxy 层 librknnrt（drop-in），AF_UNIX SOCK_SEQPACKET + SCM_RIGHTS 传递 memfd arena/dmabuf。
- 架构级修复：同一 worker 进程多 context 共用 renderD fd 必然互毁（并发错值、串行 6s/帧超时）→ **进程级 context 隔离**（每 context 独立 worker 进程），多核吞吐 172 → 490–562 FPS（**3.2×**）。
- 适配 HAP 沙箱限制：seccomp 禁 fork+exec → 改 daemon socket 模式；socket 路径、bridge 重连导致模型上下文失效（-7 CTX_INVALID）等坑逐一解决；daemon 注册为 init 开机自启服务。
- 实现零 malloc 输出通道：memfd arena shm 预分配 + int8 直读（免 worker 反量化），GET 阶段 **-90%**。

### 3. 性能：端到端 6.8× 优化（数据驱动）

- 自研 `bench_staged` 五段计时（PRE/SET/RUN/GET/POST）+ 逐帧 CSV + 7 温区记录：**证明瓶颈不在 NPU（仅 17.3%），GET 反量化+IPC 占 41.6%、CPU 后处理占 36.1%**。
- POST 粗筛：低分格子跳过 4×softmax16 DFL 解码（~95% 格子跳过），57.6 → 21.7ms。
- shm 预分配 + 三段流水线（letterbox | NPU | 后处理，slot 池 + 有界队列背压，稳态零 malloc）：端到端 **43.2 FPS**，实测贴合 NPU 理论上限。
- 30 分钟稳定性验证：11332 帧，p50 与首测完全一致，零热节流。
- 零拷贝（dmabuf）路径深度归因：逐一验证官方 create_mem/io_mem/dma_heap 路径，定性为该闭源 runtime 环境下不可用（内部池 fd 跨进程内容不一致），产出根因文档与诊断基建，改走 shm 方案（"为什么不可行"也是交付物）。

### 4. 模型：转换、量化与精度归因

- 固化 rknn-toolkit2 2.3.2 转换链（版本不匹配会静默失败，numpy 钉 1.26.4）。
- 自研 `eval_map.py`：基于 PC 模拟器的 COCO val2017 **全量 5000 图** FP16/INT8 对照评估；修复双重 un-letterbox、COCOeval imgIds 稀释（0.364→0.004 的坑）两处评估错误 → 最终口径 **INT8 损失仅 -0.4pt**。
- 移植并验证非 YOLO 系模型解码：RetinaFace PriorBox（variances 0.1/0.2）、MediaPipe 手部两级管线（2016 anchors 实现 + ROI 2.8×），模拟器与板上结果逐点一致。

### 5. 应用：RknnVision（ArkTS + NAPI + C++ 的 HAP）

- **六模式视觉演示**：图片模式（检测/分割/分类/人脸 5 点/手部 21 点）+ 摄像头实时模式（XComponent 预览 + ImageReceiver 取帧 + Canvas 叠加层，NPU 推理 8ms/帧）。
- 核心推理管线全部在 C++ 层（vision_core.cpp）：letterbox/RGA 预处理、NV21/422SP/RGBA→RGB 自适应转换、各模型解码、标注绘制、JPEG 编码；NAPI 层 runVisionAsync/runFrameAsync 异步封装。
- **免 DevEco 的命令行构建+签名+部署全流程**（WSL2 + OpenHarmony 5.1.0 command-line-tools + hap-sign-tool 三级证书链），可脚本化复现。
- 应用侧踩坑并解决：板上 ImageReceiver 实际交付 RGBA8888（与文档不符）、相册 URI 读取受限（stb_image 直读）、相机前后台切换竞态、签名 profile UDID 绑定（报 9568423）等。
- 部署基础设施：uitest uiInput/dumpLayout 实现 hdc 全流程 UI 自动化回归测试，hilog 分层过滤。

## 项目成果与亮点（简历 bullet 参考）

- **驱动/底层**：通过 LD_PRELOAD ioctl 翻译垫片使官方闭源 RKNN runtime 适配 OpenHarmony DRM 驱动，并逆向出 NPU 提交协议与多核调度机制（一手 ioctl 数据）。
- **架构设计**：设计 proxy/worker/daemon 跨进程推理架构，以进程级 context 隔离解决共享设备 fd 数据互毁问题，多核并发吞吐提升 **3.2×**。
- **性能优化**：以分段计时报表定位"瓶颈不在 NPU"后逐项击破，端到端推理 **6.3 → 43.2 FPS（6.8×）**，30 分钟长稳零热节流。
- **精度保障**：建立全量 COCO 5000 图 FP16/INT8 对照评估管线，证明 INT8 量化损失仅 **-0.4pt**，量化近乎无损。
- **产品交付**：独立完成含 6 种视觉任务（检测/分割/分类/人脸/手部/实时相机）的 OpenHarmony HAP 应用，NPU 推理 8ms/帧，实现免 IDE 命令行构建签名部署全流程。
- **工程素养**：所有结论均有板上实测数据与可复现脚本支撑；开源仓库含完整文档（项目报告、实战日志、方案、参数速查）。

## 面试可能追问的点（提前准备）

1. **为什么共享 fd 会互毁？** 同进程多 context 共用一个 renderD129 fd，NPU 提交/内存对象按 fd 会话隔离，跨 context 复用导致状态污染（并发错值、串行 submit 超时）。解法是每 context 独立 worker 进程。
2. **INT8 只掉 0.4pt 是怎么做到的？** COCO 子集校准 + toolkit 2.3.2 量化；先修好评估管线（un-letterbox 双重还原、imgIds 稀释）才得到可信结论。
3. **为什么不用零拷贝？** 实测闭源 runtime 内部 dmabuf 池跨进程 fd 身份一致但内容不一致，且 proxy 侧无脏行清理路径、自建 dma_heap 触发死锁 → 定性不可用，改 shm 预分配，实际收益（GET -90%）反超 ZC 预期。
4. **多核 3.2× 的来源？** 每任务单核提交 + 每 context 独立进程自然分散到 3 核；有 ioctl core_mask 直方图为证。
5. **最难的一个 bug？** shim fd 学习位掩码编码错误（type/nr/size 位段取错）→ fd 恒 -1 → 输出 mmap 误落 worker 内存 → Top-5 全同分；靠"PC 模拟器逐位比对"的方法论定位。

## 相关文档索引（需要细节时查这里）

- `docs/项目报告.md` — 性能优化主线完整报告（P0–P5 全数据）
- `docs/工作总结.md` — 按模块组织的工作总结（与本文档同源）
- `docs/方案.md` — P0–P5 优化方案设计与基线数据
- `docs/DAYU210部署实战日志.md` — 逐日踩坑实录
- `docs/项目参数与代码结构.md` — 代码结构与参数速查
- `进度.md` — 状态、恢复清单、常用命令
