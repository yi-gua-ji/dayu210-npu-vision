#!/bin/bash
set -e
cd /opt/ohos510
if [ ! -d 18 ]; then
  mkdir 18
  for c in ets js native previewer toolchains; do
    [ -d "$c" ] && mv "$c" 18/
  done
fi
ls 18
for c in ets js native toolchains; do
  echo "--- 18/$c:"; cat 18/$c/oh-uni-package.json 2>/dev/null | head -4
done
