#!/bin/bash
cd /mnt/d/rbq/NpuPerf/hand_models
P1="mediapipe/modules/hand_landmark/hand_detection_cpu.pbtxt"
P2="mediapipe/calculators/tflite/ssd_populate_and_set_anchors.cc"
P3="mediapipe/util/tflite/od/util/ssd_anchors.cc"
for PREFIX in "https://ghproxy.net/https://raw.githubusercontent.com" "https://mirror.ghproxy.com/https://raw.githubusercontent.com" "https://gh-proxy.com/https://raw.githubusercontent.com" "https://raw.githubusercontent.com"; do
  echo "trying $PREFIX"
  curl -sL --max-time 25 "$PREFIX/google-ai-edge/mediapipe/v0.10.14/$P1" -o t1.txt
  if ! grep -qi "Couldn't find\|404\|error" t1.txt && [ $(stat -c%s t1.txt 2>/dev/null || echo 0) -gt 500 ]; then
    cp t1.txt hand_detection_cpu.pbtxt
    curl -sL --max-time 25 "$PREFIX/google-ai-edge/mediapipe/v0.10.14/$P2" -o ssd_populate_and_set_anchors.cc
    curl -sL --max-time 25 "$PREFIX/google-ai-edge/mediapipe/v0.10.14/$P3" -o ssd_anchors.cc
    echo "SUCCESS via $PREFIX"
    break
  fi
done
ls -la hand_detection_cpu.pbtxt ssd_populate_and_set_anchors.cc ssd_anchors.cc 2>&1
