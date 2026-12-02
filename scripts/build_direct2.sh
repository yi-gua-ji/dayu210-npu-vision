#!/bin/bash
set -e
aarch64-linux-gnu-gcc -O2 -I/mnt/d/rbq/RunHe/ohos-rknnrt-main/dist/ohos-rknnrt-arm64/include /mnt/d/rbq/RunHe/scripts/test_direct2.c -o /mnt/d/rbq/RunHe/scripts/test_direct2 -ldl 2>/dev/null
echo built
