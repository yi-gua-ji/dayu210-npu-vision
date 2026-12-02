#!/bin/bash
set -e
cd /mnt/d/rbq/RunHe/ohos-rknnrt-main
export OHOS_NDK=/opt/ohos-native/native
export GNU_CC=aarch64-linux-gnu-gcc
export RUNTIME_SRC=/mnt/d/rbq/RunHe/ohos-rknnrt-main/runtime/rknn_runtime
./scripts/build_all.sh
echo "--- dist ---"
find dist -type f | head -30
