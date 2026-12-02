#!/bin/bash
# Cross-build bench_staged (musl, links the ohos-rknnrt proxy).
set -e
OHOS_CC=/opt/ohos-native/native/llvm/bin/clang
FLAGS="--target=aarch64-linux-ohos --sysroot=/opt/ohos-native/native/sysroot"
ROOT=/mnt/d/rbq

$OHOS_CC $FLAGS -O2 \
  -I$ROOT/RunHe/ohos-rknnrt-main/include \
  -I$ROOT/RunHe/demo \
  $ROOT/NpuPerf/bench_staged.c \
  -o $ROOT/NpuPerf/bench_staged \
  -L$ROOT/RunHe/ohos-rknnrt-main/dist/ohos-rknnrt-arm64/lib \
  -lrknnrt -lm
echo "bench_staged built"

$OHOS_CC $FLAGS -O2 \
  -I$ROOT/RunHe/ohos-rknnrt-main/include \
  -I$ROOT/RunHe/demo \
  $ROOT/NpuPerf/bench_pipe.c \
  -o $ROOT/NpuPerf/bench_pipe \
  -L$ROOT/RunHe/ohos-rknnrt-main/dist/ohos-rknnrt-arm64/lib \
  -lrknnrt -lm -lpthread
echo "bench_pipe built"
