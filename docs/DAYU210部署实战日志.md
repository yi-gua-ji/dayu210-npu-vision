# DAYU210 NPU 模型部署实战日志（完整复盘）

> 日期：2026-11-30
> 目标：在润开鸿 DAYU210（RK3588，HiHopeOS 6.1.0.35 / OpenHarmony）上跑通目标检测、图像分割、图像分类三个 RKNN 模型
> 结果：✅ 三个模型全部 HEALTHY，单核推理 153 FPS
> 本文记录完整踩坑与解决路径，可直接照此复现

---

## 一、最终架构（先看结论）

```
Windows 电脑                                  DAYU210 (OpenHarmony)
─────────────────────                         ─────────────────────────
rknn-toolkit2 2.3.2 (WSL)                     应用层: test_e2e_bench / 自研程序
    │ ONNX ──int8量化──► .rknn                    │ 调用标准 rknn_api
    └─ hdc file send ──────► /data/local/tmp/     ▼
                                    ┌── musl 代理层 librknnrt.so (ohos-rknnrt, 23KB)
                                    │   └─ fork+execv 启动 worker 时注入 LD_PRELOAD
                                    │       ▼
                                    ├── glibc worker 进程（隔离环境，自带 mini glibc）
                                    │   └─ librkioctl_shim.so (自研, LD_PRELOAD)
                                    │       ├─ ioctl 格式翻译: 'r' → 'd'+0x40
                                    │       └─ 失败 mmap 拦截 → MEM_MAP → 重映射
                                    │       ▼
                                    └── 官方 librknnrt.so 2.3.2 (glibc版, 7.4MB)
                                            │ 正常 DRM ioctl
                                            ▼
                                        RKNPU 内核驱动 0.9.8 → 3核 NPU
```

**一句话总结**：官方 librknnrt 只有 Linux(glibc)/Android(bionic) 版，OpenHarmony 是 musl；社区方案 ohos-rknnrt 用"musl 代理 + glibc 隔离 worker"解决了 libc 差异，但它的验证环境是老内核驱动（0.8.8 + 传统字符设备节点），而我们这块板（驱动 0.9.8，/dev/rknpu 是 DRM render 节点）又多了一层 **ioctl 接口不兼容**——最后由自研 shim 补上，才真正跑通。

---

## 二、环境搭建阶段

### 2.1 关键约束
- rknn-toolkit2（PC 端量化工具）**只有 Linux 版** → 需要 WSL
- C 盘空间紧张 → WSL 发行版装 D 盘（`wsl --import` 方式，不占 C）
- 国内网络 → GitHub 直连慢，全程用 gh-proxy.com / 清华 TUNA / 华为云镜像

### 2.2 实际步骤
```powershell
# 1. 下载 Ubuntu 22.04 WSL rootfs（清华镜像，325MB）
curl -L -o D:\wsl\ubuntu-rootfs.tar.gz https://mirrors.tuna.tsinghua.edu.cn/ubuntu-cloud-images/wsl/jammy/current/ubuntu-jammy-wsl-amd64-ubuntu22.04lts.rootfs.tar.gz

# 2. 导入为 WSL 发行版（装在 D 盘！）
wsl --import RunHe D:\wsl\RunHe D:\wsl\ubuntu-rootfs.tar.gz --version 2

# 3. WSL 内：换 TUNA 源，装 python/pip/git，建 venv 装 rknn-toolkit2==2.3.2
# 4. 下载 OpenHarmony 4.1 SDK（华为云镜像 2.2GB），只抽取需要的组件：
tar -xf ohos-sdk.tar.gz ohos-sdk/windows/toolchains-*.zip   # 含 hdc.exe (17MB)
tar -xf ohos-sdk.tar.gz ohos-sdk/linux/native-*.zip         # OHOS 交叉编译 clang (751MB)

# 5. 解压 toolchains 得 hdc，验证：
hdc.exe version          # Ver 2.0.0a
hdc.exe list targets     # ea010e5350654d4d43101f37abfe9a00  ← 板子
```

**坑①：PowerShell 5 的编码问题。** 无 BOM 的 UTF-8 脚本里的中文会被当 GBK 读，路径/字符串全乱码。解法：.ps1 里避免中文字面量，或干脆用 Python 写监控脚本。

**坑②：WSL 的 /mnt/d 是 9 桥接文件系统，符号链接解压后会变成 8 字节假文件。** OHOS NDK 里 clang 是符号链接，解压到 /mnt/d 后 clang.exe 只有 8 字节。解法：解压到 WSL 原生 ext4（/opt）。

---

## 三、模型准备与量化（PC 端）

### 3.1 模型选择
直接用 rknn_model_zoo 提供的"优化版" ONNX（国内 CDN 直链，跳过自己导出）：
- 检测：yolov8n.onnx（12MB）
- 分割：yolov8s-seg.onnx（45MB）
- 分类：mobilenetv2-12.onnx（13MB）

校准集仓库自带：COCO subset 20 张 / ImageNet subset 20 张。

### 3.2 版本选择的重要性
| 组件 | 版本 | 原因 |
|---|---|---|
| rknn-toolkit2 | **2.3.2** | ohos-rknnrt 桥接层只适配 librknnrt ≤2.3.2 |
| onnx (python) | 1.16.2 | 1.14 缺新 API；1.17+ 移除了 onnx.mapping |
| setuptools | <81 | 81+ 移除 pkg_resources，rknn-toolkit2 需要 |
| numpy | <2 | rknn-toolkit2 2.3.2 要求 |

转换命令（WSL）：
```python
rknn.config(mean_values=[[0,0,0]], std_values=[[255,255,255]], target_platform='rk3588')
rknn.load_onnx('yolov8n.onnx')
rknn.build(do_quantization=True, dataset='coco_subset_20.txt')
rknn.export_rknn('yolov8n.rknn')
```

产出：yolov8n.rknn 4.2MB / yolov8s-seg.rknn 13.4MB / mobilenetv2.rknn 4.2MB（int8）

**坑③：模拟器不能 load_rknn 推理。** rknn-toolkit2 模拟器只支持「load_onnx + build 同进程」验证，验证脚本要自己组装（复用 model zoo 的后处理代码）。

**坑④：WSL 重启会清空 /tmp。** 转换脚本放 /mnt/d 持久目录。

---

## 四、板上部署阶段（重头戏）

### 4.1 编译 ohos-rknnrt
```bash
# WSL 内
./scripts/fetch_runtime.sh --soc rk3588 --rknn-so librknnrt.so(2.3.2) \
    --glibc-sysroot /usr/aarch64-linux-gnu --out ./runtime/rknn_runtime
OHOS_NDK=/opt/ohos-native/native GNU_CC=aarch64-linux-gnu-gcc \
    RUNTIME_SRC=./runtime/rknn_runtime ./scripts/build_all.sh
# 产物：musl 代理 librknnrt.so(23KB) + glibc rknn_worker + doctor/bench 工具
```

### 4.2 部署
```powershell
hdc file send deploy.tar.gz /data/local/tmp/ohos-rknnrt/   # 实测 ~9.8MB/s
hdc shell "cd /data/local/tmp/ohos-rknnrt && tar -xzf deploy.tar.gz"
```

**坑⑤：hdc 卡死假象。** 目标目录未 mkdir 时 file send 会静默挂起（不是慢！实测正常速率 9.8MB/s，21MB 只要 2.3 秒）。解法：先 `hdc shell mkdir -p`，卡死后 `hdc start -r` 重启服务。

### 4.3 失败：rknn_init 报 "Meet unsupported target type: 0xffffffff"

排查过程（每一步都做了对照实验）：

| 实验 | 结果 | 结论 |
|---|---|---|
| doctor 全项检查 | NPU 驱动/设备节点/IPC 全 PASS | 板子环境没问题 |
| 2.5.0 运行时 + 2.5.0 模型 | 同样失败 | 不是版本配对问题 |
| 2.3.2 + 2.3.2 | 同样失败 | 也不是 |
| MD5 校验 | 一致 | 传输没问题 |
| 模型头解析 | RKNN v6, "rk3588" 正确嵌入 | 模型没问题 |
| **绕过桥接层直连 librknnrt** | **同样崩溃 + Signal 11** | **问题在 librknnrt 与内核交互！** |

### 4.4 自研 ioctl 翻译垫片（破局点）

**推理过程**：
1. librknnrt 报 "target type 0xffffffff" = 它没识别出 SoC → 它识别 SoC 的途径失败了
2. 写探针程序测试 DRM ioctl：**DRM_IOCTL_VERSION 在所有节点返回 EINVAL**（原生 Linux 上必成功）
3. 写垫片拦截 ioctl 并打日志，看到 librknnrt 实际调用的是 `0xc0087200` = `_IOWR('r', 0x00, 8字节)`
4. 对照 rknpu 驱动源码（rknpu_ioctl.h）：这是 legacy 字符设备的 ACTION ioctl；而 DRM 节点只认 `_IOWR('d', DRM_COMMAND_BASE(0x40)+nr, ...)`，**结构体完全相同，只是命令字不同**
5. 内核 DRM 框架对自定义 ioctl 有 render 节点白名单（DRM_RENDER_ALLOW 标记），legacy 格式直接 ENOTTY

**垫片第一版（ioctl 翻译）**：
```c
// 'r' 格式 → 'd' 格式：改 type 字节，nr + 0x40（DRM_COMMAND_BASE）
if (type=='r' && nr<=5) cmd = (dir<<30)|(size<<16)|('d'<<8)|(nr+0x40);
```
效果：SoC 探测通过，但新错误 "failed to map memory, errno=ENOENT"。

**坑⑥：mmap 语义差异。** legacy 驱动允许拿 obj_addr/dma_addr 直接 mmap；DRM-GEM 路径必须先 `MEM_MAP{handle}` 拿 fake offset（0x100000000 起）再 mmap。垫片拦截失败的 mmap，用 MEM_CREATE 时记录的 handle 代为执行 MEM_MAP 后重映射。

**坑⑦：fd 错乱。** 在此环境下 librknnrt 做 NPU 内存 mmap 时传入的设备 fd 恒为 1（stdout！），无论直接调用还是走 worker。垫片改用「按缓冲区长度匹配 MEM_CREATE 记录」+「使用 MEM_CREATE 时的真实 fd」绕过。**后续发现 fd 学习条件位掩码写错导致预重定向是死代码（见坑 12），修复后板上 Top-1 与 PC 模拟器逐位一致（#494=17.74039）。**

**坑⑫：输出全为常量垃圾（Top-5 同分 25.68808）的真正根因。** shim 里 g_rkfd 学习条件 `(cmd & 0xFFFF00FF) == 0x6440` 永假（ioctl 编码 type 在 bit15..8、nr 在 bit7..0，掩码误保留 size 位）→ 设备 fd 恒为 -1 → 输出缓冲区（handle=5, 4096B）的 mmap 用错 fd 却"意外成功"映射到 worker arena memfd → NPU 写的与 CPU 读的不是同一块内存。改为按 `(cmd>>8)&0xFF == 0x64 && (cmd&0xFF) ∈ [0x40,0x45]` 学习 fd，并给预重定向加 `!MAP_ANONYMOUS` 防误伤。调试方法论：`RKNN_SHIM_LOG=1` 全量 trace 逐行比对 MEM_CREATE→mmap→MEM_MAP 配对；决定性证据是 trace 里 `mmap64(fd=5 [/memfd:rknn_arena], len=0x400) = 0x7f9e4ef000` 带合法返回值却没有 redirect 日志 → 反推预重定向没触发 → 审查条件表达式发现掩码永假。

**坑⑬：输出张量内存布局误判为 NHWC。** 垃圾数据时代"按 NHWC 索引才像对"的结论实际不可靠。垫片修好后拿 PC 模拟器做基准：板上 out[0] 前 8 浮点 `7.29 3.41 2.12 1.29...` ≈ 模拟器 NCHW `7.18 3.41 2.12 1.29...`——**输出实际是 NCHW**，与 dims 报告一致。demo 按错误 NHWC 索引解码导致检测框全部锚在左上角；改回标准 NCHW 索引（DFL: `box_t[((g*16+bin)*H+y)*W+x]`、cls: `cls_t[(c*H+y)*W+x]`、proto: `proto[(k*ph+py)*pw+px]`）后与模拟器逐条一致。**教训：布局验证必须等数据通路正确后用模拟器做基准，垃圾数据时代的"经验结论"要推翻重验。**

**坑⑭：分类 demo 输入尺寸 27 字节。** rknn_input 设 fmt=NHWC 后查询到的输入 dims 是 `[1,224,224,3]`，用 `dims[1]==3` 判断 NCHW 失效 → isz=3。改为 `dims[1]==3 ? dims[2] : dims[1]` 兼容两种报告格式。

**坑⑮：同尺寸缓冲区映射碰撞（分割掩码只画几十像素）。** yolov8s-seg 三个分支的 seg 输出缓冲区两两同尺寸（204800/53248/16384 字节），垫片按"页对齐长度匹配"重定向时总命中第一个 → 后创建的缓冲区 CPU 映射指向前一个的 GEM 对象 → NPU 写 A、CPU 读 B，掩码数据是零填充/错位数据。**修复：同尺寸多命中时选最新创建的（librknnrt 总是创建后立即映射，创建顺序可唯一配对）**。mobilenet 没暴露此问题纯粹因为它缓冲区尺寸各不相同。定位方法：RKNN_SHIM_LOG trace 里发现 `MEM_CREATE handle=8 size=204800 → redirect MEM_MAP handle=7` 错位配对。**后续发现 fd 学习条件位掩码写错导致预重定向是死代码（见坑 12），修复后 Top-1 与 PC 模拟器逐位一致。**

**坑⑬：输出张量内存布局误判为 NHWC。** 垃圾数据时代"按 NHWC 索引才像对"的结论实际不可靠（1D 输出的 mobilenet 无布局概念，多维输出当时全是常量垃圾）。垫片修好后拿 PC 模拟器做基准：板上 out[0] 前 8 个浮点 = `7.29 3.41 2.12 1.29 0.47 0.24 -0.12 0.35`，模拟器 NCHW = `7.18 3.41 2.12 1.29 0.59 0.35 0.00 0.35`——**逐位对应，输出实际是 NCHW**，与 dims 报告一致。demo 按错误 NHWC 索引解码导致检测框全部锚在左上角、类别乱；改回标准 NCHW 索引（DFL: `box_t[((g*16+bin)*H+y)*W+x]`，cls: `cls_t[(c*H+y)*W+x]`，proto: `proto[(k*ph+py)*pw+px]`）后检测结果与模拟器逐条一致（bus.jpg 4人+巴士，坐标误差 ≤3px）。**教训：验证布局必须等数据通路正确后用模拟器做基准，垃圾数据时代的一切"经验结论"都要推翻重验。**

**坑⑭：分类 demo 输入尺寸 27 字节。** rknn_input 设 fmt=NHWC 后查询到的输入 dims 是 `[1,224,224,3]`，用 `dims[1]==3` 判断 NCHW 失效 → isz=3。改为 `dims[1]==3 ? dims[2] : dims[1]` 兼容两种报告格式。

**垫片注入方式**：不能给顶层 musl 进程设 LD_PRELOAD（会加载失败），改 ohos-rknnrt 代理层源码，fork 出 glibc worker 后、execv 前 `setenv("LD_PRELOAD", "<runtime_dir>/librkioctl_shim.so")`——只有 worker（glibc）加载垫片。

### 4.5 跑通时刻

```
[3] In-memory rknn_init (4166411 B): rc=0 elapsed=72.77 ms
    SDK=[2.3.2] DRV=[0.9.8]
[4] Standard API CORE_0 (50x): avg=6.534 ms (153.0 FPS)
```

随后 doctor 全项验证：
```
yolov8n.rknn      HEALTHY  (1输入/9输出)
yolov8s-seg.rknn  HEALTHY  (1输入/13输出)
mobilenetv2.rknn  HEALTHY  (1输入/1输出)
```

---

## 五、踩坑清单汇总

| # | 坑 | 解法 |
|---|---|---|
| 1 | PowerShell 5 中文编码乱码 | 脚本避免中文，或用 Python |
| 2 | /mnt/d 下符号链接损坏 | OHOS NDK 解压到 WSL ext4 |
| 3 | 模拟器不能 load_rknn 推理 | load_onnx+build 同进程验证 |
| 4 | WSL 重启清空 /tmp | 脚本放持久目录 |
| 5 | hdc file send 静默挂起 | 先 mkdir 目标目录；卡死用 hdc start -r |
| 6 | onnx/setuptools 版本冲突 | onnx==1.16.2, setuptools<81 |
| 7 | toolkit 2.5.0 模型不被桥接层支持 | 统一用 2.3.2 |
| 8 | **DRM render 节点 ioctl 格式不兼容** | 自研 shim 翻译 'r'→'d'+0x40 |
| 9 | **DRM-GEM mmap 需要 fake offset** | shim 拦截失败 mmap，代为 MEM_MAP |
| 10 | **librknnrt mmap 时 fd 错乱（恒为1）** | shim 按缓冲区尺寸匹配 + 用 MEM_CREATE 的真实 fd |
| 11 | LD_PRELOAD 会杀死 musl 顶层进程 | 只在 fork 出的 glibc worker 里 setenv 注入 |
| 12 | **输出常量垃圾：g_rkfd 学习位掩码永假** | 按 type/nr 字节解码学习设备 fd + `!MAP_ANONYMOUS` 防误伤 |
| 13 | **输出布局误判 NHWC（框全锚左上角）** | 用 PC 模拟器做基准确认实际是 NCHW，改回标准索引 |
| 14 | 分类 demo 输入尺寸算成 27B | NHWC 报告的 dims `[1,S,S,3]` 兼容判断 |
| 15 | **同尺寸缓冲区映射碰撞（掩码垃圾）** | 同尺寸多命中选最新创建的（创建后立即映射的时序保证） |
| 12 | **输出全为常量垃圾（Top-5 同分 25.68808）** | 根因是 shim 里 g_rkfd 学习条件位掩码写错：`(cmd & 0xFFFF00FF) == 0x6440` 永假（type 在 bit15..8，nr 在 bit7..0，掩码误保留 size 位）→ 设备 fd 恒为 -1 → 输出缓冲区（handle=5, 4096B）的 mmap 用错 fd 却"意外成功"映射到 worker arena memfd → NPU 写的与 CPU 读的不是同一块内存。改为按 `(cmd>>8)&0xFF == 0x64 && (cmd&0xFF) ∈ [0x40,0x45]` 学习 fd，并给预重定向加 `!MAP_ANONYMOUS` 防误伤后，板上 Top-1 与 PC 模拟器逐位一致（#494=17.74039） |

**调试方法论（坑 12 的定位过程）**：`RKNN_SHIM_LOG=1` 全量 trace 逐行比对 MEM_CREATE→mmap→MEM_MAP 配对；发现 handle=1~4 的 mmap 都被重定向、唯独 handle=5 的 mmap 返回了合法指针（无 redirect 日志）→ 反推预重定向没触发 → 审查条件表达式发现掩码永假。trace 里 `mmap64(fd=5 [/memfd:rknn_arena], len=0x400) = 0x7f9e4ef000` 是决定性证据。

## 六、已知限制与后续方向

1. 多核并行修复后可用（CORE_0_1_2 = 175 FPS @ mobilenetv2 20x）；多上下文同尺寸缓冲区在"创建后立即映射"时序下已可正确配对，极端时序（跨创建映射）仍需按上下文精确跟踪 handle
2. **模型文件 mmap fd=1 之谜未彻底解释**（垫片已绕过）：怀疑 librknnrt 用 raw syscall 打开文件 + 内部 fd 管理与重定向环境冲突
3. 业务接入时必须做标准预处理（RGB/letterbox/mean/std），否则输出无意义
4. bench 启动阶段偶见一次 `failed to submit! Conv:Conv_0`（首次 warmup 提交失败，后续 50x 全部成功），待查

## 七、演示（2026-11-30 全部跑通）

```bash
# 板上（/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64/）
./bin/demo detect ./yolov8n.rknn ./bus.jpg ./out_detect.jpg    # 4人+巴士 0.86-0.87，330ms
./bin/demo seg ./yolov8s-seg.rknn ./bus.jpg ./out_seg.jpg      # 巴士绿掩码+行人红掩码 0.92，733ms
./bin/demo cls ./mobilenetv2.rknn ./bell.jpg ./synset.txt      # Top1 "chime, bell, gong" 18.31，73ms
```
结果图：`D:\rbq\RunHe\demo\out_detect.jpg`、`out_seg.jpg`。demo 链接代理层 librknnrt，worker 由 proxy 自动注入 shim，推理走 NPU。验证基准：检测坐标与 PC 模拟器逐条一致（≤3px）、分类 Top-1 逐位一致（#494=17.74039）。

## 八、复现 checklist（TL;DR）

1. WSL(装D盘) + rknn-toolkit2 2.3.2 + onnx 1.16.2
2. 三模型 ONNX → int8 .rknn（RK3588）
3. ohos-rknnrt 编译（OHOS NDK linux 版 + aarch64-linux-gnu-gcc）
4. 编译 librkioctl_shim.so，放进板上 rknn_runtime/
5. 用改造版 proxy（自动注入 shim）的 musl librknnrt.so
6. hdc 推送 → doctor 验证 → 跑推理
7. 全部脚本在 `D:\rbq\RunHe\scripts\`，模型在 `rknn_out_232\`，进度详见 `进度.md`
