#!/bin/bash
set -e
aarch64-linux-gnu-gcc -shared -fPIC -O2 /mnt/d/rbq/RunHe/scripts/rkioctl_shim.c -o /mnt/d/rbq/RunHe/scripts/librkioctl_shim.so -ldl
echo "shim built"
