#!/bin/bash
set -e
python3 -m venv /opt/rknn232-venv
/opt/rknn232-venv/bin/pip install -q -i https://pypi.tuna.tsinghua.edu.cn/simple 'rknn-toolkit2==2.3.2' 'setuptools<81' 'numpy<2' 2>&1 | tail -2
/opt/rknn232-venv/bin/python -c 'from rknn.api import RKNN; import rknn; print("toolkit 2.3.2 OK")'
mkdir -p /mnt/d/rbq/RunHe/rknn_out_232
DS=/mnt/d/rbq/RunHe/rknn_model_zoo/datasets

cat > /tmp/conv232.py << 'EOF'
import sys
from rknn.api import RKNN

def convert(onnx, mean, std, dataset, out):
    rknn = RKNN(verbose=False)
    rknn.config(mean_values=mean, std_values=std, target_platform='rk3588')
    assert rknn.load_onnx(model=onnx) == 0, 'load fail ' + onnx
    assert rknn.build(do_quantization=True, dataset=dataset) == 0, 'build fail'
    assert rknn.export_rknn(out) == 0, 'export fail'
    print('OK:', out)

DS = '/mnt/d/rbq/RunHe/rknn_model_zoo/datasets'
M = '/mnt/d/rbq/RunHe/models'
O = '/mnt/d/rbq/RunHe/rknn_out_232'
convert(M+'/yolov8n.onnx', [[0,0,0]], [[255,255,255]], DS+'/COCO/coco_subset_20.txt', O+'/yolov8n.rknn')
convert(M+'/yolov8s-seg.onnx', [[0,0,0]], [[255,255,255]], DS+'/COCO/coco_subset_20.txt', O+'/yolov8s-seg.rknn')
convert(M+'/mobilenetv2-12.onnx', [[255*0.485, 255*0.456, 255*0.406]], [[255*0.229, 255*0.224, 255*0.225]], DS+'/imagenet/ILSVRC2012_img_val_samples/dataset_20.txt', O+'/mobilenetv2.rknn')
EOF
/opt/rknn232-venv/bin/python /tmp/conv232.py
ls -la /mnt/d/rbq/RunHe/rknn_out_232/
