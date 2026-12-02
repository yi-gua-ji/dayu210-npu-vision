#!/usr/bin/env bash
# End-to-end cross-build, ABI layout verification, ELF audit, and packaging script.
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
DIST_DIR="${DIST_DIR:-$ROOT_DIR/dist/ohos-rknnrt-arm64}"

OHOS_NDK="${OHOS_NDK:-/opt/openharmony/12/native}"
OHOS_CC="${OHOS_CC:-$OHOS_NDK/llvm/bin/clang}"
OHOS_SYSROOT="${OHOS_SYSROOT:-$OHOS_NDK/sysroot}"
OHOS_STRIP="${OHOS_STRIP:-$OHOS_NDK/llvm/bin/llvm-strip}"
OHOS_READELF="${OHOS_READELF:-$OHOS_NDK/llvm/bin/llvm-readelf}"

GNU_CC="${GNU_CC:-aarch64-linux-gnu-gcc}"
GNU_SYSROOT="${GNU_SYSROOT:-}"
GNU_STRIP="${GNU_STRIP:-aarch64-linux-gnu-strip}"

RUNTIME_SRC="${RUNTIME_SRC:-}"

rm -rf "$BUILD_DIR" "$DIST_DIR"
mkdir -p "$BUILD_DIR/ohos" "$BUILD_DIR/glibc" "$DIST_DIR"/{include,lib/rknn_runtime,bin}

echo "=== [1/4] Building OpenHarmony (musl) proxy librknnrt.so + doctor + tests ==="
OHOS_FLAGS="--target=aarch64-linux-ohos --sysroot=$OHOS_SYSROOT"
cmake -S "$ROOT_DIR" -B "$BUILD_DIR/ohos" -G Ninja \
  -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER="$OHOS_CC" \
  -DCMAKE_C_FLAGS="$OHOS_FLAGS -O2" \
  -DCMAKE_EXE_LINKER_FLAGS="$OHOS_FLAGS" \
  -DCMAKE_SHARED_LINKER_FLAGS="$OHOS_FLAGS" \
  -DCMAKE_BUILD_TYPE=Release \
  -DOHOS_RKNNRT_BUILD_PROXY=ON \
  -DOHOS_RKNNRT_BUILD_WORKER=OFF \
  -DOHOS_RKNNRT_BUILD_TESTS=ON
cmake --build "$BUILD_DIR/ohos" --parallel

echo "=== [2/4] Building Linux (glibc) isolated rknn_worker + ABI check ==="
GNU_FLAGS="-O2"
[ -n "$GNU_SYSROOT" ] && GNU_FLAGS="$GNU_FLAGS --sysroot=$GNU_SYSROOT"
cmake -S "$ROOT_DIR" -B "$BUILD_DIR/glibc" -G Ninja \
  -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER="$GNU_CC" \
  -DCMAKE_C_FLAGS="$GNU_FLAGS" \
  -DCMAKE_EXE_LINKER_FLAGS="$GNU_FLAGS" \
  -DCMAKE_BUILD_TYPE=Release \
  -DOHOS_RKNNRT_BUILD_PROXY=OFF \
  -DOHOS_RKNNRT_BUILD_WORKER=ON \
  -DOHOS_RKNNRT_BUILD_TESTS=ON
cmake --build "$BUILD_DIR/glibc" --parallel

echo "=== [3/4] Staging & Stripping Delivery Package ==="
cp -f "$ROOT_DIR/include/rknn_api.h" "$ROOT_DIR/include/ohos_rknnrt_bridge.h" "$DIST_DIR/include/"
cp -f "$BUILD_DIR/ohos/librknnrt.so" "$DIST_DIR/lib/"
cp -f "$BUILD_DIR/ohos/rknn_ohos_doctor" "$BUILD_DIR/ohos/test_e2e_bench" "$BUILD_DIR/ohos/test_multicore_bench" "$BUILD_DIR/ohos/test_abi_layout_ohos" "$DIST_DIR/bin/"
cp -f "$BUILD_DIR/glibc/rknn_worker" "$DIST_DIR/lib/rknn_runtime/"
cp -f "$BUILD_DIR/glibc/test_abi_layout_glibc" "$DIST_DIR/lib/rknn_runtime/"

if [ -n "$RUNTIME_SRC" ] && [ -d "$RUNTIME_SRC" ]; then
  cp -a "$RUNTIME_SRC/." "$DIST_DIR/lib/rknn_runtime/"
fi

"$OHOS_STRIP" --strip-unneeded \
  "$DIST_DIR/lib/librknnrt.so" \
  "$DIST_DIR/bin/rknn_ohos_doctor" \
  "$DIST_DIR/bin/test_e2e_bench" \
  "$DIST_DIR/bin/test_multicore_bench" \
  "$DIST_DIR/bin/test_abi_layout_ohos"
"$GNU_STRIP" --strip-unneeded \
  "$DIST_DIR/lib/rknn_runtime/rknn_worker" \
  "$DIST_DIR/lib/rknn_runtime/test_abi_layout_glibc"

echo "=== [4/4] ELF & ABI Audit ==="
AUDIT_FAIL=0
for f in "$DIST_DIR/lib/librknnrt.so" "$DIST_DIR/bin/rknn_ohos_doctor" "$DIST_DIR/bin/test_e2e_bench" "$DIST_DIR/bin/test_multicore_bench"; do
  echo "--- $(basename "$f") ($(stat -c %s "$f") B) ---"
  "$OHOS_READELF" -l "$f" | grep -i interpreter || true
  "$OHOS_READELF" -d "$f" | grep -E "SONAME|NEEDED|RUNPATH|RPATH" || true
  if "$OHOS_READELF" -d "$f" | grep -qE "libc\.so\.6|libstdc\+\+|libc\+\+_shared|GLIBC"; then
    echo "[FAIL] Unexpected runtime dependency in $f" >&2
    AUDIT_FAIL=$((AUDIT_FAIL + 1))
  fi
done

echo "--- Exported symbols in librknnrt.so ---"
"$OHOS_READELF" --dyn-syms "$DIST_DIR/lib/librknnrt.so" | awk '$4=="FUNC" && $7!="UND" {print $8}' | sort

if [ "$AUDIT_FAIL" -ne 0 ]; then
  echo "ELF AUDIT FAILED ($AUDIT_FAIL)" >&2
  exit 1
fi
echo "BUILD_AND_AUDIT_OK: $DIST_DIR"
