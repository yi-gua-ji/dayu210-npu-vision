# Reproducible cross-build environment for ohos-rknnrt
# Requires providing an OpenHarmony Native SDK archive/directory at build or mount time.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    ninja-build \
    curl \
    ca-certificates \
    gcc-aarch64-linux-gnu \
    g++-aarch64-linux-gnu \
    libc6-dev-arm64-cross \
    libstdc++6-arm64-cross \
    file \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
# Mount OpenHarmony Native SDK at /opt/openharmony/12/native and run:
#   ./scripts/fetch_runtime.sh --soc rk3588 --rknn 2.3.2
#   RUNTIME_SRC=./runtime/rknn_runtime ./scripts/build_all.sh
