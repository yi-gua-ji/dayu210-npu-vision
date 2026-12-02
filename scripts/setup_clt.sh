#!/bin/bash
set -e
mkdir -p /opt/ohos-clt
cd /opt/ohos-clt
if [ ! -f .extracted ]; then
  unzip -q -o /mnt/d/wsl/commandline-tools-510.zip
  touch .extracted
fi
ls
echo "--- structure:"
ls bin 2>/dev/null | head -20
ls sdk 2>/dev/null || true
ls tool 2>/dev/null || true
