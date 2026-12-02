#!/bin/bash
set -e
cd /opt
if [ ! -f ohos-native/native/llvm/bin/clang ]; then
  rm -rf ohos-native
  mkdir -p ohos-native && cd ohos-native
  unzip -o -q /mnt/d/wsl/ohos-sdk/linux/native-linux-x64-4.1.7.5-Release.zip
fi
cd /opt/ohos-native
ls -la native/llvm/bin/clang | head -2
./native/llvm/bin/clang --version | head -1
