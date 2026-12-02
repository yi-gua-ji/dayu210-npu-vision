#!/bin/bash
set -e
mkdir -p /opt/ohos510
cd /opt/ohos510
if [ ! -d ohos-sdk/linux ]; then
  tar -xzf /mnt/d/wsl/ohos-sdk-510.tar.gz --wildcards "ohos-sdk/linux/*.zip"
fi
for z in ohos-sdk/linux/*.zip; do
  echo "extract $z"
  unzip -q -o "$z"
done
ls /opt/ohos510
echo "--- package info:"
find /opt/ohos510 -maxdepth 3 -name "oh-uni-package.json" | head -3
f=$(find /opt/ohos510 -maxdepth 3 -name "oh-uni-package.json" | head -1)
cat "$f" 2>/dev/null || true
