#!/bin/bash
cd /mnt/d/rbq/NpuPerf/hand_models
curl -sL --max-time 30 "https://api.github.com/repos/D-Robotics/hand_landmarks_mediapipe/git/trees/develop?recursive=1" -o hl_tree.json
python3 - <<'EOF'
import json
d = json.load(open('hl_tree.json'))
for t in d.get('tree', []):
    print(t['path'])
EOF
