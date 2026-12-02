# MediaPipe hand pipeline simulator verification (RK3588 fp16 rknn):
#   stage 1: hand_detector (192x192, 2016 anchors) -> palm boxes + NMS
#   stage 2: hand_landmarks (224x224) -> 21 keypoints mapped back
import math, os, sys
import cv2
import numpy as np
from rknn.api import RKNN

BASE = '/mnt/d/rbq/NpuPerf/hand_models'
IMG_PATH = os.path.join(BASE, 'example.jpg')


def generate_anchors(input_size=192, strides=[8, 16, 16, 16],
                     min_scale=0.1484375, max_scale=0.75,
                     aspect_ratios=[1.0], interpolated_ar=1.0,
                     offset_x=0.5, offset_y=0.5, fixed_anchor_size=True):
    """MediaPipe SsdAnchorsCalculator port (order: stride8 group first,
    then stride16 group; y outer, x inner, scale order per position)."""
    def calc_scale(i, n):
        return (min_scale + max_scale) * 0.5 if n == 1 else \
               min_scale + (max_scale - min_scale) * i / (n - 1)
    anchors = []
    layer_id = 0
    while layer_id < len(strides):
        scales = []
        last = layer_id
        while last < len(strides) and strides[last] == strides[layer_id]:
            s = calc_scale(last, len(strides))
            for _ in aspect_ratios:
                scales.append(s)
            if interpolated_ar > 0:
                s_next = 1.0 if last == len(strides) - 1 else calc_scale(last + 1, len(strides))
                scales.append(math.sqrt(s * s_next))
            last += 1
        fm = math.ceil(input_size / strides[layer_id])
        for y in range(fm):
            for x in range(fm):
                for s in scales:
                    h = w = 1.0 if fixed_anchor_size else s
                    anchors.append(((x + offset_x) / fm, (y + offset_y) / fm, w, h))
        layer_id = last
    return anchors


def nms(boxes, scores, thr=0.3):
    if len(boxes) == 0:
        return []
    x1, y1, x2, y2 = boxes[:, 0], boxes[:, 1], boxes[:, 2], boxes[:, 3]
    areas = (x2 - x1) * (y2 - y1)
    order = scores.argsort()[::-1]
    keep = []
    while order.size > 0:
        i = order[0]
        keep.append(i)
        xx1 = np.maximum(x1[i], x1[order[1:]])
        yy1 = np.maximum(y1[i], y1[order[1:]])
        xx2 = np.minimum(x2[i], x2[order[1:]])
        yy2 = np.minimum(y2[i], y2[order[1:]])
        w = np.maximum(0, xx2 - xx1)
        h = np.maximum(0, yy2 - yy1)
        o = w * h / (areas[i] + areas[order[1:]] - w * h + 1e-9)
        order = order[np.where(o <= thr)[0] + 1]
    return keep


def iou(a, b):
    x1 = max(a[0], b[0]); y1 = max(a[1], b[1])
    x2 = min(a[2], b[2]); y2 = min(a[3], b[3])
    w = max(0, x2 - x1); h = max(0, y2 - y1)
    return w * h / max(1e-9, (a[2]-a[0])*(a[3]-a[1]) + (b[2]-b[0])*(b[3]-b[1]) - w*h)


def main():
    img = cv2.imread(IMG_PATH)
    ih, iw, _ = img.shape
    print(f'image {iw}x{ih}')

    # ---- stage 1: palm detection ----
    rk1 = RKNN(verbose=False)
    rk1.config(mean_values=[[128, 128, 128]], std_values=[[128, 128, 128]],
               target_platform='rk3588')
    if rk1.load_tflite(os.path.join(BASE, 'extracted/hand_detector.tflite')) != 0:
        sys.exit('load detector failed')
    if rk1.build(do_quantization=False) != 0:
        sys.exit('build detector failed')
    if rk1.init_runtime() != 0:
        sys.exit('init detector failed')

    det_in = cv2.resize(img, (192, 192))[..., ::-1]  # RGB
    outs = rk1.inference(inputs=[det_in])
    regressors, classificators = outs[0][0], outs[1][0]  # (2016,18), (2016,)
    anchors = np.array(generate_anchors(), dtype=np.float32)
    print(f'anchors: {anchors.shape}')

    scores = 1.0 / (1.0 + np.exp(-np.clip(classificators, -100, 100)))
    cand = scores > 0.5
    print(f'candidates >0.5: {cand.sum()}')

    boxes, lmks, scs = [], [], []
    for i in np.where(cand)[0]:
        a = anchors[i]
        r = regressors[i] / 192.0
        cx, cy = r[0] + a[0], r[1] + a[1]
        bw, bh = r[2], r[3]
        x1, y1 = cx - bw / 2, cy - bh / 2
        x2, y2 = cx + bw / 2, cy + bh / 2
        pts = []
        for k in range(7):
            pts.append((r[4 + k * 2] + a[0], r[5 + k * 2] + a[1]))
        boxes.append((x1 * iw, y1 * ih, x2 * iw, y2 * ih))
        lmks.append([(px * iw, py * ih) for px, py in pts])
        scs.append(float(scores[i]))

    keep = nms(np.array(boxes) if boxes else np.zeros((0, 4)), np.array(scs))
    print(f'after nms: {len(keep)} palms')
    if not keep:
        print('NO PALM DETECTED'); sys.exit(2)

    vis = img.copy()
    palm_rois = []
    for ki in keep:
        b = boxes[ki]
        cv2.rectangle(vis, (int(b[0]), int(b[1])), (int(b[2]), int(b[3])), (0, 255, 0), 2)
        cv2.putText(vis, f'{scs[ki]:.2f}', (int(b[0]), int(b[1]) - 6),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.7, (0, 255, 0), 2)
        # ROI: expand palm box (center shift along wrist->middle-MCP dir skipped
        # in v1; use generous fixed expansion like D-Robotics norm_ratio ~2.8)
        cx, cy = (b[0] + b[2]) / 2, (b[1] + b[3]) / 2
        side = max(b[2] - b[0], b[3] - b[1]) * 2.8
        rx1 = int(max(0, cx - side / 2)); ry1 = int(max(0, cy - side / 2))
        rx2 = int(min(iw, cx + side / 2)); ry2 = int(min(ih, cy + side / 2))
        palm_rois.append((rx1, ry1, rx2, ry2))
    rk1.release()

    # ---- stage 2: landmarks (only first palm for verification) ----
    rx1, ry1, rx2, ry2 = palm_rois[0]
    roi = img[ry1:ry2, rx1:rx2]
    roi_sq = cv2.resize(roi, (224, 224))[..., ::-1][np.newaxis]  # add batch dim

    rk2 = RKNN(verbose=False)
    rk2.config(mean_values=[[128, 128, 128]], std_values=[[128, 128, 128]],
               target_platform='rk3588')
    if rk2.load_tflite(os.path.join(BASE, 'extracted/hand_landmarks_detector.tflite')) != 0:
        sys.exit('load landmark failed')
    if rk2.build(do_quantization=False) != 0:
        sys.exit('build landmark failed')
    if rk2.init_runtime() != 0:
        sys.exit('init landmark failed')
    louts = rk2.inference(inputs=[roi_sq])
    coords = louts[0][0].reshape(21, 3)      # (63,) -> 21x3, x,y in 0..224
    hscore = float(1.0 / (1.0 + np.exp(-louts[1][0][0])))
    handed = float(1.0 / (1.0 + np.exp(-louts[2][0][0])))
    print(f'landmark hand score={hscore:.3f} handedness(left=?)={handed:.3f}')
    rw, rh = rx2 - rx1, ry2 - ry1
    for j, (px, py, pz) in enumerate(coords):
        x = int(rx1 + px / 224 * rw)
        y = int(ry1 + py / 224 * rh)
        cv2.circle(vis, (x, y), 4, (0, 0, 255), -1)
        cv2.putText(vis, str(j), (x + 4, y - 4), cv2.FONT_HERSHEY_SIMPLEX, 0.35, (255, 255, 0), 1)
    rk2.release()

    out = '/mnt/d/rbq/NpuPerf/hand_models/pipeline_result.jpg'
    cv2.imwrite(out, vis)
    print('saved:', out)


if __name__ == '__main__':
    main()
