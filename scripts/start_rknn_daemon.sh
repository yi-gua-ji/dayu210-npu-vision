#!/system/bin/sh
# Start/stop rknn_worker in Daemon Mode for the RknnVision app.
# Adapted to the board layout /data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64/
# and injects librkioctl_shim.so (DRM ioctl translation) via LD_PRELOAD.
set -eu

ACTION="${1:-start}"
RUNTIME_DIR="/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64/lib/rknn_runtime"
# Socket lives inside the app sandbox view: the app sees /data/storage/el2/base
# which is bind-mounted to /data/app/el2/100/base/<bundle>. Root daemon creates
# the socket at the real path; HAP connects via its sandbox path (0666 mode).
SOCK_PATH="/data/app/el2/100/base/com.runhe.rknnvision/haps/entry/files/rknn_bridge.sock"
PID_FILE="/data/local/tmp/rknn_bridge.pid"
SOCK_MODE="0666"

case "$ACTION" in
  fg)
    # foreground mode for init supervision: exec the worker directly
    # (init kills the whole process group when the service exits,
    #  so daemonizing from an init service gets the child killed too)
    if [ -S "$SOCK_PATH" ] && [ -f "$PID_FILE" ] && kill -0 "$(cat "$PID_FILE")" 2>/dev/null; then
      echo "already running (pid=$(cat "$PID_FILE"))"
      sleep infinity
      exit 0
    fi
    rm -f "$SOCK_PATH" "$PID_FILE"
    # init may start us before the data partition is mounted; wait for it
    i=0
    while [ ! -d /data/app/el2/100/base ] && [ $i -lt 120 ]; do
      sleep 1
      i=$((i + 1))
    done
    export LD_PRELOAD=$RUNTIME_DIR/librkioctl_shim.so
    exec "$RUNTIME_DIR/ld-linux-aarch64.so.1" \
      --library-path "$RUNTIME_DIR" \
      "$RUNTIME_DIR/rknn_worker" \
      --daemon "$SOCK_PATH" --socket-mode "$SOCK_MODE" \
      --rknn-lib "$RUNTIME_DIR/librknnrt.so"
    ;;
  start)
    if [ -f "$PID_FILE" ] && kill -0 "$(cat "$PID_FILE")" 2>/dev/null; then
      echo "rknn_worker daemon already running (pid=$(cat "$PID_FILE"))"
      exit 0
    fi
    # NOTE: LD_PRELOAD must be set only for the worker process (inside sh -c),
    # otherwise the musl `nohup` binary itself tries to load the glibc shim.
    nohup /system/bin/sh -c \
      "LD_PRELOAD=$RUNTIME_DIR/librkioctl_shim.so exec '$RUNTIME_DIR/ld-linux-aarch64.so.1' --library-path '$RUNTIME_DIR' '$RUNTIME_DIR/rknn_worker' --daemon '$SOCK_PATH' --socket-mode '$SOCK_MODE' --rknn-lib '$RUNTIME_DIR/librknnrt.so'" \
      > /data/local/tmp/rknn_daemon.log 2>&1 < /dev/null &
    echo $! > "$PID_FILE"
    sleep 1
    if [ -S "$SOCK_PATH" ]; then
      echo "Started rknn_worker daemon pid=$(cat "$PID_FILE") sock=$SOCK_PATH"
    else
      echo "WARN: daemon started but socket not found yet"
    fi
    ;;
  stop)
    if [ -f "$PID_FILE" ]; then
      kill "$(cat "$PID_FILE")" 2>/dev/null || true
      rm -f "$PID_FILE" "$SOCK_PATH"
      echo "Stopped rknn_worker daemon"
    else
      echo "No PID file at $PID_FILE"
    fi
    ;;
  status)
    if [ -f "$PID_FILE" ] && kill -0 "$(cat "$PID_FILE")" 2>/dev/null; then
      echo "Running (pid=$(cat "$PID_FILE"), sock=$SOCK_PATH)"
    else
      echo "Not running"
      exit 1
    fi
    ;;
  *)
    echo "Usage: $0 {start|stop|status}"
    exit 2
    ;;
esac
