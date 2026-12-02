#!/bin/bash
cd /mnt/d/rbq/NpuPerf/hand_models
curl -sL --max-time 30 "https://raw.githubusercontent.com/D-Robotics/palm_detection_mediapipe/develop/include/post_process/anchors.h" -o anchors.h
head -40 anchors.h
echo "..."
wc -l anchors.h
