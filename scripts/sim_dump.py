import sys
sys.path.insert(0, '/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/python')
import yolov8 as Y8
from py_utils.coco_utils import COCO_test_helper
import cv2, numpy as np
from rknn.api import RKNN

rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0,0,0]], std_values=[[255,255,255]], target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/yolov8n.onnx') == 0
assert rknn.build(do_quantization=True, dataset='/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/COCO/coco_subset_20.txt') == 0
assert rknn.init_runtime() == 0
co = COCO_test_helper(enable_letter_box=True)
img = cv2.imread('/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/model/bus.jpg')
img = co.letter_box(im=img.copy(), new_shape=(Y8.IMG_SIZE[1], Y8.IMG_SIZE[0]), pad_color=(0,0,0))
img = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
outputs = rknn.inference(inputs=[np.expand_dims(img, 0)])
print('num outputs:', len(outputs))
for i, o in enumerate(outputs[:4]):
    print(f'out[{i}] shape={o.shape} first8={o.flatten()[:8]}')
boxes, classes, scores = Y8.post_process(outputs)
print('sim detections:', len(scores))
for b, c, s in list(zip(boxes, classes, scores))[:6]:
    print('  %-14s %.3f box=%s' % (Y8.CLASSES[int(c)], float(s), [int(x) for x in b]))
