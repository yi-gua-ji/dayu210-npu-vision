

## 坑⑭ 自训模型推理输出全零（glibc+shim 直连路径的坑）

**现象**：glibc 二进制 + LD_PRELOAD 垫片 + 真身 librknnrt 直连，rknn_init/提交全部成功（176K submits），但 outputs_get 返回的 buffer 全是 0（conf 恒 = sigmoid(0) = 0.500）。同样代码在 RKNN 模拟器上结果正确。换 2.2/2.3.2 工具链、加 sigmoid/去 sigmoid 均无效。

**根因推断**：垫片直连路径下输出内存映射在 NPU 真实推理时不生效（与坑⑦ fd、坑⑨ mapping 同族），提交计数正常但 CPU 读不到结果。

**解法（照抄 demo.c 架构）**：
1. 模型改 model-zoo 风格导出（每分支输出 DFL 原始框 [1,64,H,W] + sigmoid 类别 [1,1,H,W]，基线 6 输出），工具链 2.3.2 转换，UINT8/NHWC 输入；
2. 二进制用 OHOS SDK 编成 **musl** 版（clang++ --target=aarch64-linux-ohos，-lc++_shared），**链接 dist/ohos-rknnrt-arm64/lib/librknnrt.so 代理层**（rpath $ORIGIN），rknn_init 用**文件路径方式**；
3. 链接时库必须放在源文件之后（lld --as-needed 会丢弃前面用不到的共享库）；
4. PowerShell 写的脚本喂给 WSL/板端前必须去 BOM 和 CRLF。

**结果**：真实 conf 波动、报警留证正常。结论：**自定义模型一律走代理层 musl 路径，不要走 glibc+垫片直连**。
