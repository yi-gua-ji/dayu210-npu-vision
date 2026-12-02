# Deep-dive: find anchor constants near the output ops of hand_detector.tflite.
import numpy as np
import tensorflow as tf

interp = tf.lite.Interpreter(model_path='/mnt/d/rbq/NpuPerf/hand_models/extracted/hand_detector.tflite')
interp.allocate_tensors()
det = {i: t for i, t in enumerate(interp.get_tensor_details())}

# output tensors: find indices 276, 279 (from earlier dump)
print('--- brute force 2D tensor scan ---')

# fallback: brute force all 2D tensors and any tensor whose values look like anchors (0..1 range, 2-4 cols)
for i, t in sorted(det.items()):
    sh = t['shape']
    if sh is None or sh.size == 0:
        continue
    if sh.size == 2 and sh[0] >= 64 and sh[1] <= 8:
        try:
            a = interp.get_tensor(i)
        except Exception:
            continue
        print(f'tensor {i}: name={t["name"][:50]!r} shape={a.shape} min={a.min():.3f} max={a.max():.3f}')
        if a.shape[1] >= 2:
            print('   sample:', a[:2])
