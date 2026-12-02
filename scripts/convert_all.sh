#!/bin/bash
set -e
source /opt/rknn-venv/bin/activate
ZOO=/mnt/d/rbq/RunHe/rknn_model_zoo/examples
OUT=/mnt/d/rbq/RunHe/rknn_out
mkdir -p $OUT

echo "===== 1. yolov8n detection ====="
cd $ZOO/yolov8/python
python convert.py /mnt/d/rbq/RunHe/models/yolov8n.onnx rk3588 i8 $OUT/yolov8n.rknn

echo "===== 2. yolov8s-seg segmentation ====="
cd $ZOO/yolov8_seg/python
python convert.py /mnt/d/rbq/RunHe/models/yolov8s-seg.onnx rk3588 i8 $OUT/yolov8s-seg.rknn

echo "===== 3. mobilenetv2 classification ====="
cd $ZOO/mobilenet/python
python convert.py /mnt/d/rbq/RunHe/models/mobilenetv2-12.onnx rk3588 i8 $OUT/mobilenetv2.rknn

echo "===== ALL DONE ====="
ls -la $OUT
