#!/bin/bash
cd /mnt/d/rbq/NpuPerf/hand_models
for BR in develop main master; do
  curl -sL --max-time 30 "https://api.github.com/repos/D-Robotics/palm_detection_mediapipe/git/trees/$BR?recursive=1" -o palm_tree.json
  if ! grep -q '"Not Found"' palm_tree.json; then echo "branch=$BR OK"; break; fi
done
python3 - <<'EOF'
import json
d = json.load(open('palm_tree.json'))
for t in d.get('tree', []):
    print(t['path'])
EOF
