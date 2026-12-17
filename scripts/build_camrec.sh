#!/bin/bash
# Build CamRec HAP in WSL (same toolchain as RknnVision).
set -e
export CLT=/opt/ohos-clt/command-line-tools
export PATH="$CLT/bin:$CLT/tool/node/bin:$PATH"
export DEVECO_SDK_HOME="/opt/ohos510"
export NODE_HOME="$CLT/tool/node"
export OHOS_BASE_SDK_HOME="/opt/ohos510"

PROJ=/mnt/d/rbq/RunHe/app/CamRec
cd "$PROJ"

echo "=== ohpm install ==="
"$CLT/bin/ohpm" install --all 2>&1 | tail -3

echo "=== hvigor build (debug hap) ==="
# clean build: hvigor incremental build misses module.json5/resource changes (known pit)
rm -rf entry/build/default/intermediates entry/build/default/outputs
hvigorw --mode module -p module=entry@default -p product=default assembleHap --no-daemon 2>&1 | tail -15
echo "=== artifacts:"
find entry/build -name "*.hap" 2>/dev/null
