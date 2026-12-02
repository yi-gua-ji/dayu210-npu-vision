#!/bin/bash
set -e
source /opt/rknn-venv/bin/activate
pip install -q -i https://pypi.tuna.tsinghua.edu.cn/simple opencv-python-headless scipy 2>&1 | tail -1
cd /mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/python
python yolov8.py --model_path /mnt/d/rbq/RunHe/rknn_out/yolov8n.rknn 2>&1 | grep -v "it/s\]" | tail -25
