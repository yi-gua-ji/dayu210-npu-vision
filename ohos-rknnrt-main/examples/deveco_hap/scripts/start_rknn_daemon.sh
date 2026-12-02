#!/system/bin/sh
# Helper script to start/stop rknn_worker in Daemon Mode on OpenHarmony boards
# (recommended when serving restricted DevEco Studio HAP sandboxes).
#
# SPDX-License-Identifier: Apache-2.0
set -eu

ACTION="${1:-start}"
RUNTIME_DIR="${RKNN_RUNTIME_DIR:-/data/local/tmp/ohos-rknnrt/lib/rknn_runtime}"
SOCK_PATH="${RKNN_SOCK_PATH:-/data/local/tmp/rknn_bridge.sock}"
PID_FILE="${RKNN_PID_FILE:-/data/local/tmp/rknn_bridge.pid}"
SOCK_MODE="${RKNN_SOCK_MODE:-0666}"

case "$ACTION" in
  start)
    if [ -f "$PID_FILE" ] && kill -0 "$(cat "$PID_FILE")" 2>/dev/null; then
      echo "rknn_worker daemon already running (pid=$(cat "$PID_FILE"))"
      exit 0
    fi
    "$RUNTIME_DIR/ld-linux-aarch64.so.1" \
      --library-path "$RUNTIME_DIR" \
      "$RUNTIME_DIR/rknn_worker" \
      --daemon "$SOCK_PATH" \
      --socket-mode "$SOCK_MODE" \
      --rknn-lib "$RUNTIME_DIR/librknnrt.so" &
    echo $! > "$PID_FILE"
    echo "Started rknn_worker daemon pid=$! sock=$SOCK_PATH"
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
