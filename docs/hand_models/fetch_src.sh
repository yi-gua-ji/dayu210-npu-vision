#!/bin/bash
cd /mnt/d/rbq/NpuPerf/hand_models
BASE="https://raw.githubusercontent.com/D-Robotics/palm_detection_mediapipe/develop"
curl -sL --max-time 30 "$BASE/src/post_process/anchors.cpp" -o anchors.cpp
curl -sL --max-time 30 "$BASE/src/post_process/palm_det_output_parser.cpp" -o palm_det_output_parser.cpp
curl -sL --max-time 30 "$BASE/src/post_process/palm_det_parser.cpp" -o palm_det_parser.cpp
ls -la *.cpp
grep -n "anchor" anchors.cpp | head -5
