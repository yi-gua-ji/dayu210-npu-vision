#!/bin/bash
cd /mnt/d/rbq/NpuPerf/hand_models
BASE="https://raw.githubusercontent.com/D-Robotics/hand_landmarks_mediapipe/develop"
curl -sL --max-time 30 "$BASE/src/post_process/hand_lmk_parser.cpp" -o hand_lmk_parser.cpp
curl -sL --max-time 30 "$BASE/src/mono2d_hand_lmk_node.cpp" -o mono2d_hand_lmk_node.cpp
ls -la hand_lmk_parser.cpp mono2d_hand_lmk_node.cpp
grep -n "63\|landmarks\|sigmoid\|clamp\|handed\|score" hand_lmk_parser.cpp | head -20
