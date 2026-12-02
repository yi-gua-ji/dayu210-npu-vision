#!/bin/bash
set -e
cd /mnt/d/rbq/RunHe/ohos-rknnrt-main
./scripts/fetch_runtime.sh --soc rk3588 --rknn-so /mnt/d/rbq/RunHe/models/librknnrt.so --glibc-sysroot /usr/aarch64-linux-gnu --out ./runtime/rknn_runtime
echo "--- runtime dir ---"
ls -la runtime/rknn_runtime/
