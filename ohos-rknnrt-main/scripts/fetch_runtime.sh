#!/usr/bin/env bash
# Compliantly assemble the isolated glibc + official Rockchip librknnrt.so runtime bundle.
# Neither proprietary Rockchip binaries nor LGPL glibc binaries are committed to git.
#
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

SOC="rk3588"
RKNN_VER="2.3.2"
OUT_DIR="./runtime/rknn_runtime"
GLIBC_SYSROOT=""
RKNN_LOCAL_SO=""

usage() {
  cat <<EOF
Usage: $0 [options]
  --soc <rk3588|rk3576|rk3568|rk3566>  Target Rockchip SoC (default: rk3588)
  --rknn <2.3.2|1.6.0|1.5.2>           Official Rockchip librknnrt version (default: 2.3.2)
  --rknn-so <path>                     Use a local official librknnrt.so instead of downloading
  --glibc-sysroot <dir>                Extract minimal 7 glibc libs from a local aarch64 sysroot
  --out <dir>                          Output runtime directory (default: ./runtime/rknn_runtime)
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --soc) SOC="$2"; shift 2 ;;
    --rknn) RKNN_VER="$2"; shift 2 ;;
    --rknn-so) RKNN_LOCAL_SO="$2"; shift 2 ;;
    --glibc-sysroot) GLIBC_SYSROOT="$2"; shift 2 ;;
    --out) OUT_DIR="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage; exit 2 ;;
  esac
done

mkdir -p "$OUT_DIR"

# 1. Obtain official Rockchip librknnrt.so
if [ -n "$RKNN_LOCAL_SO" ]; then
  echo "[fetch] Using local librknnrt.so: $RKNN_LOCAL_SO"
  cp -f "$RKNN_LOCAL_SO" "$OUT_DIR/librknnrt.so"
else
  SOC_UPPER=$(echo "$SOC" | tr '[:lower:]' '[:upper:]')
  case "$RKNN_VER" in
    2.*)
      URL="https://raw.githubusercontent.com/airockchip/rknn-toolkit2/v${RKNN_VER}/rknpu2/runtime/Linux/librknn_api/aarch64/librknnrt.so"
      ;;
    1.5.2|1.6.0)
      if [ "$SOC_UPPER" = "RK3568" ] || [ "$SOC_UPPER" = "RK3566" ]; then
        SOC_DIR="RK356X"
      else
        SOC_DIR="$SOC_UPPER"
      fi
      URL="https://raw.githubusercontent.com/rockchip-linux/rknpu2/v${RKNN_VER}/runtime/${SOC_DIR}/Linux/librknn_api/aarch64/librknnrt.so"
      ;;
    *)
      echo "Unsupported --rknn version: $RKNN_VER (use 2.3.2, 1.6.0, 1.5.2 or --rknn-so)" >&2
      exit 2
      ;;
  esac
  echo "[fetch] Downloading official Rockchip librknnrt.so ($RKNN_VER) from:"
  echo "        $URL"
  curl -fL --retry 3 --max-time 90 -o "$OUT_DIR/librknnrt.so.tmp" "$URL"
  mv -f "$OUT_DIR/librknnrt.so.tmp" "$OUT_DIR/librknnrt.so"
fi

# 2. Extract minimal 7-file aarch64 glibc runtime (~4.9 MB)
GLIBC_FILES=(
  ld-linux-aarch64.so.1
  libc.so.6
  libm.so.6
  libdl.so.2
  libpthread.so.0
  libstdc++.so.6
  libgcc_s.so.1
)

if [ -n "$GLIBC_SYSROOT" ]; then
  echo "[fetch] Extracting minimal aarch64 glibc runtime from sysroot: $GLIBC_SYSROOT"
  for f in "${GLIBC_FILES[@]}"; do
    found=$(find "$GLIBC_SYSROOT" \( -type f -o -type l \) -name "$f" 2>/dev/null | head -n 1 || true)
    if [ -z "$found" ]; then
      echo "[error] Missing $f in $GLIBC_SYSROOT" >&2
      exit 1
    fi
    cp -L "$found" "$OUT_DIR/$f"
  done
else
  echo "[fetch] Auto-extracting minimal aarch64 glibc runtime from host cross-toolchain or apt..."
  SEARCH_ROOTS=(/usr/aarch64-linux-gnu /opt/sysroots/linux-aarch64-glibc231 /opt/toolchains/linux-aarch64)
  for f in "${GLIBC_FILES[@]}"; do
    found=""
    for root in "${SEARCH_ROOTS[@]}"; do
      [ -d "$root" ] || continue
      found=$(find "$root" \( -type f -o -type l \) -name "$f" 2>/dev/null | head -n 1 || true)
      [ -n "$found" ] && break
    done
    if [ -z "$found" ]; then
      echo "[error] Could not locate $f. Pass --glibc-sysroot <dir> (or install gcc-aarch64-linux-gnu / libc6-arm64-cross)." >&2
      exit 1
    fi
    cp -L "$found" "$OUT_DIR/$f"
  done
fi

chmod 755 "$OUT_DIR/ld-linux-aarch64.so.1"
echo "[fetch] Runtime bundle ready at $OUT_DIR:"
ls -lh "$OUT_DIR"
du -sh "$OUT_DIR"
