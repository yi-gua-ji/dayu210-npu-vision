#!/bin/bash
set -e
source /opt/rknn-venv/bin/activate
DS=/mnt/d/rbq/RunHe/rknn_model_zoo/datasets

cat > /tmp/sim_yolov8.py << 'EOF'
import sys, os
sys.path.insert(0, '/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/python')
import cv2, numpy as np
import yolov8 as Y8
from coco_test_helper import COCO_test_helper
from rknn.api import RKNN

rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0,0,0]], std_values=[[255,255,255]], target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/yolov8n.onnx') == 0
assert rknn.build(do_quantization=True, dataset='DS/COCO/coco_subset_20.txt') == 0
assert rknn.init_runtime() == 0
co = COCO_test_helper(enable_letter_box=True)
for name in ['bus.jpg']:
    img = cv2.imread('/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/model/' + name)
    img = co.letter_box(im=img.copy(), new_shape=(Y8.IMG_SIZE[1], Y8.IMG_SIZE[0]), pad_color=(0,0,0))
    img = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
    outputs = rknn.inference(inputs=[img])
    boxes, classes, scores = Y8.post_process(outputs)
    print('=== yolov8n sim detections (%s): %d ===' % (name, len(scores)))
    for b, c, s in zip(boxes, classes, scores):
        print('  %-15s %.3f  box=%s' % (Y8.CLASSES[int(c)], float(s), [int(x) for x in b]))
EOF
sed -i "s|DS|$DS|g" /tmp/sim_yolov8.py
python /tmp/sim_yolov8.py 2>&1 | grep -v "it/s\]\|W onnxruntime\|Warning" | tail -20

echo "===== yolov8s-seg sim ====="
cat > /tmp/sim_seg.py << 'EOF'
import sys
sys.path.insert(0, '/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8_seg/python')
import cv2, numpy as np
import yolov8_seg as Y8S
from coco_test_helper import COCO_test_helper
from rknn.api import RKNN

rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0,0,0]], std_values=[[255,255,255]], target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/yolov8s-seg.onnx') == 0
assert rknn.build(do_quantization=True, dataset='DS/COCO/coco_subset_20.txt') == 0
assert rknn.init_runtime() == 0
co = COCO_test_helper(enable_letter_box=True)
img = cv2.imread('/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8_seg/model/bus.jpg')
img = co.letter_box(im=img.copy(), new_shape=(Y8S.IMG_SIZE[1], Y8S.IMG_SIZE[0]), pad_color=(0,0,0))
img = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
outputs = rknn.inference(inputs=[img])
print('seg outputs:', [o.shape for o in outputs])
boxes, classes, scores, masks = Y8S.post_process(outputs)
print('=== yolov8s-seg sim detections: %d ===' % len(scores))
for b, c, s in zip(boxes, classes, scores):
    print('  %-15s %.3f  box=%s' % (Y8S.CLASSES[int(c)], float(s), [int(x) for x in b]))
EOF
sed -i "s|DS|$DS|g" /tmp/sim_seg.py
python /tmp/sim_seg.py 2>&1 | grep -v "it/s\]\|W onnxruntime\|Warning" | tail -20

echo "===== mobilenetv2 sim ====="
cd /mnt/d/rbq/RunHe/rknn_model_zoo/examples/mobilenet/python
cp mobilenet.py mobilenet_sim.py
sed -i "s/default='rk3566'/default='rk3588'/" mobilenet_sim.py
python mobilenet_sim.py --model /mnt/d/rbq/RunHe/models/mobilenetv2-12.onnx 2>&1 | grep -v "it/s\]\|Warning" | tail -12
