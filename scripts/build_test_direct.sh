#!/bin/bash
set -e
aarch64-linux-gnu-gcc -O2 /mnt/d/rbq/RunHe/scripts/test_direct.c -o /mnt/d/rbq/RunHe/scripts/test_direct -ldl
file /mnt/d/rbq/RunHe/scripts/test_direct | head -1
