# Convert MediaPipe hand models (tflite) to RKNN fp16, verify with dummy input.
import os, sys
import numpy as np
from rknn.api import RKNN

MODELS = [
    ('extracted/hand_detector.tflite', 192, 'hand_detector_fp16.rknn'),
    ('extracted/hand_landmarks_detector.tflite', 224, 'hand_landmarks_fp16.rknn'),
]
BASE = '/mnt/d/rbq/NpuPerf/hand_models'

for src, size, dst in MODELS:
    rknn = RKNN(verbose=False)
    rknn.config(mean_values=[[128, 128, 128]], std_values=[[128, 128, 128]],
                target_platform='rk3588')
    print(f'--> {src} (input {size}x{size})', flush=True)
    if rknn.load_tflite(model=os.path.join(BASE, src)) != 0:
        print('load_tflite FAILED'); sys.exit(1)
    if rknn.build(do_quantization=False) != 0:
        print('build FAILED'); sys.exit(1)
    if rknn.init_runtime() != 0:
        print('init_runtime FAILED'); sys.exit(1)
    dummy = np.random.randint(0, 255, (1, size, size, 3), dtype=np.uint8)
    outs = rknn.inference(inputs=[dummy])
    print(f'    outputs: {[o.shape for o in outs]}', flush=True)
    if rknn.export_rknn(os.path.join(BASE, dst)) != 0:
        print('export FAILED'); sys.exit(1)
    print(f'    exported {dst}', flush=True)
    rknn.release()
print('ALL_DONE')
