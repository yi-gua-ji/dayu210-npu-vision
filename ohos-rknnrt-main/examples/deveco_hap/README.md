# OpenHarmony DevEco Studio HAP (ArkTS + N-API) Example

Complete OpenHarmony **API 12 (Stage Model)** template showing non-blocking **3-core parallel RKNN NPU inference** from ArkTS using `ohos-rknnrt`.

## Included Files

```text
examples/deveco_hap/
├── entry/src/main/
│   ├── cpp/
│   │   ├── CMakeLists.txt                       # Builds libohos_rknn_napi.so
│   │   ├── rknn_napi.cpp                        # N-API C++ binding (napi_create_async_work)
│   │   └── types/libohos_rknn_napi/
│   │       ├── index.d.ts                       # TypeScript declarations for ArkTS
│   │       └── oh-package.json5
│   └── ets/pages/Index.ets                      # ArkTS 3-core Promise.all() NPU UI page
└── scripts/
    └── start_rknn_daemon.sh                     # Start/stop rknn_worker daemon on device
```

## Integration Steps in DevEco Studio

1. Create a standard **Native C++** project (API 12, `arm64-v8a`) in DevEco Studio.
2. Copy `entry/src/main/cpp/*` and `entry/src/main/ets/pages/Index.ets` into your module.
3. Add `"libohos_rknn_napi.so": "file:./src/main/cpp/types/libohos_rknn_napi"` to `entry/oh-package.json5` `dependencies`.
4. Copy `dist/ohos-rknnrt-arm64/lib/librknnrt.so` into `entry/libs/arm64-v8a/` and `include/*.h` into `entry/src/main/cpp/include/` (or pass `-DOHOS_RKNNRT_DIR=...` via `externalNativeOptions.arguments` in `build-profile.json5`).
5. Place your `.rknn` model (e.g. `mobilenet_v1.rknn`) and test image in `entry/src/main/resources/rawfile/`.

## Deployment Modes

### Option A: Daemon Socket Mode (Recommended for Strict HAP Sandboxes)
In non-privileged HAP sandboxes, SELinux often restricts direct `execve()` from app data directories or direct access to `/dev/dri/renderD129`.
1. Push `ohos-rknnrt-arm64` + `scripts/start_rknn_daemon.sh` to the board and run:
   ```sh
   sh start_rknn_daemon.sh start
   ```
2. In ArkTS (`Index.ets`), toggle **Daemon Socket Mode** (`rknn.configure({ daemonSocket: '/data/local/tmp/rknn_bridge.sock' })`).
3. Tap **Run 3-Core Parallel NPU Inference** — `Promise.all()` runs `CORE_0`, `CORE_1`, and `CORE_2` simultaneously in the background via `napi_create_async_work` without blocking the ArkTS UI thread.

### Option B: Embedded Auto-Spawn Mode (Custom System / Industrial Devices)
Extract `lib/rknn_runtime/` to `${context.filesDir}/rknn_runtime` (`chmod +x ld-linux-aarch64.so.1 rknn_worker`) and call:
```ts
rknn.configure({ runtimeDir: `${ctx.filesDir}/rknn_runtime`, daemonSocket: '' });
```
