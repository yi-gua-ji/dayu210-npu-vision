#!/bin/bash
# Build RknnVision HAP in WSL with OpenHarmony commandline-tools.
set -e
export CLT=/opt/ohos-clt/command-line-tools
export PATH="$CLT/bin:$CLT/tool/node/bin:$PATH"
export DEVECO_SDK_HOME="/opt/ohos510"
export NODE_HOME="$CLT/tool/node"
export OHOS_BASE_SDK_HOME="/opt/ohos510"

PROJ=/mnt/d/rbq/RunHe/app/RknnVision
cd "$PROJ"

echo "=== ohpm install ==="
"$CLT/bin/ohpm" install --all 2>&1 | tail -5

echo "=== hvigor build (debug hap) ==="
hvigorw --mode module -p module=entry@default -p product=default assembleHap --no-daemon 2>&1 | tail -30
echo "=== build done, artifacts:"
find . -name "*.hap" -newer build-profile.json5 2>/dev/null || find "$PROJ/entry/build" -name "*.hap" 2>/dev/null
