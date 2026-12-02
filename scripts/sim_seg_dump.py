import sys
sys.path.insert(0, '/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8_seg/python')
import yolov8_seg as S8
from py_utils.coco_utils import COCO_test_helper
import cv2, numpy as np
import torch
import torch.nn.functional as F
from rknn.api import RKNN

rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0,0,0]], std_values=[[255,255,255]], target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/yolov8s-seg.onnx') == 0
assert rknn.build(do_quantization=True,
                  dataset='/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/COCO/coco_subset_20.txt') == 0
assert rknn.init_runtime() == 0
co = COCO_test_helper(enable_letter_box=True)
img = cv2.imread('/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/model/bus.jpg')
img = co.letter_box(im=img.copy(), new_shape=(S8.IMG_SIZE[1], S8.IMG_SIZE[0]), pad_color=(0,0,0))
img = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
outputs = rknn.inference(inputs=[np.expand_dims(img, 0)])
boxes, classes, scores, seg_img = S8.post_process(outputs)
print('sim seg dets:', len(scores))
for i, (b, c, s) in enumerate(zip(boxes, classes, scores)):
    m = seg_img[i]
    print('  %-14s %.3f mask_px=%d segcoef[0..3]=%s box=%s' % (
        S8.CLASSES[int(c)], float(s), int(m.sum()),
        ' '.join('%.3f' % v for v in outputs[3].flatten()[:0]) if False else 'n/a',
        [int(x) for x in b]))
# dump seg coefficients at each det center pixel (branch0 stride8 grid) for comparison
seg0 = outputs[3]  # [1,32,80,80]
for i, (b, c, s) in enumerate(zip(boxes, classes, scores)):
    cx = int((b[0]+b[2])/2/8); cy = int((b[1]+b[3])/2/8)
    cx = min(cx, 79); cy = min(cy, 79)
    coef = seg0[0, :, cy, cx]
    print('  det%d center grid(%d,%d) coef[0..3]=%s' % (i, cx, cy, ' '.join('%.3f' % v for v in coef[:4])))
