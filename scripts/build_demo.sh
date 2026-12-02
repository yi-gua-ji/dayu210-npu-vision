#!/bin/bash
set -e
export PATH=/opt/ohos-native/native/llvm/bin:$PATH
D=/mnt/d/rbq/RunHe/demo
R=/mnt/d/rbq/RunHe/ohos-rknnrt-main/dist/ohos-rknnrt-arm64
clang --target=aarch64-linux-ohos --sysroot=/opt/ohos-native/native/sysroot \
  -O2 -I$R/include \
  -Wl,-rpath,\$ORIGIN/../lib -L$R/lib -lrknnrt \
  $D/demo.c -o $D/demo
echo "build OK"
file $D/demo | head -1
