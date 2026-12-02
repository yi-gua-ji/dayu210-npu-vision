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
s = out[3].flatten()
print('sim seg samples: off100=%.3f off1718=%.3f off2920=%.3f off6400=%.3f off100000=%.3f off200000=%.3f'
      % (s[100], s[1718], s[2920], s[6400], s[100000], s[200000]))
print('sim seg frac<-1.5:', float((s < -1.5).mean()))
