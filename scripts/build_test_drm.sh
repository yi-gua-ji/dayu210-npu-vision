#!/bin/bash
set -e
aarch64-linux-gnu-gcc -O2 /mnt/d/rbq/RunHe/scripts/test_drm.c -o /mnt/d/rbq/RunHe/scripts/test_drm_static -static
echo built
