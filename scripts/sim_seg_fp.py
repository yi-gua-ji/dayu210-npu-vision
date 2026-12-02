import numpy as np, cv2
from rknn.api import RKNN

rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0, 0, 0]], std_values=[[255, 255, 255]], target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/yolov8s-seg.onnx') == 0
assert rknn.build(do_quantization=True,
                  dataset='/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/COCO/coco_subset_20.txt') == 0
assert rknn.init_runtime() == 0
img = cv2.imread('/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/model/bus.jpg')
rgb = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
out = rknn.inference(inputs=[np.expand_dims(rgb, 0)])
s = out[3]
print('seg NCHW[:16]:', ' '.join('%.3f' % v for v in s.flatten()[:16]))
print('seg NHWC[:16]:', ' '.join('%.3f' % v for v in s.transpose(0, 2, 3, 1).flatten()[:16]))
p = out[12]
print('proto NCHW[:8]:', ' '.join('%.3f' % v for v in p.flatten()[:8]))
print('proto NHWC[:8]:', ' '.join('%.3f' % v for v in p.transpose(0, 2, 3, 1).flatten()[:8]))
