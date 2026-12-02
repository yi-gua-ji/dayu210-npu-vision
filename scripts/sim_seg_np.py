import numpy as np
import torch
import cv2
from rknn.api import RKNN

IMG_SIZE = 640
OBJ_THRESH = 0.25
NMS_THRESH = 0.45
CLASSES = ("person", "bicycle", "car", "motorbike ", "aeroplane ", "bus ", "train", "truck ", "boat", "traffic light",
           "fire hydrant", "stop sign ", "parking meter", "bench", "bird", "cat", "dog ", "horse ", "sheep", "cow",
           "elephant", "bear", "zebra ", "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
           "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard", "surfboard",
           "tennis racket", "bottle", "wine glass", "cup", "fork", "knife ", "spoon", "bowl", "banana", "apple",
           "sandwich", "orange", "broccoli", "carrot", "hot dog", "pizza ", "donut", "cake", "chair", "sofa",
           "pottedplant", "bed", "diningtable", "toilet ", "tvmonitor", "laptop\t", "mouse\t", "remote ",
           "keyboard ", "cell phone", "microwave ", "oven ", "toaster", "sink", "refrigerator ", "book", "clock",
           "vase", "scissors ", "teddy bear ", "hair drier", "toothbrush")

def sigmoid(x): return 1 / (1 + np.exp(-x))

def dfl(position):
    x = torch.tensor(position)
    n, c, h, w = x.shape
    p_num = 4
    mc = c // p_num
    y = x.reshape(n, p_num, mc, h, w)
    y = y.softmax(2)
    acc_metrix = torch.tensor(range(mc)).float().reshape(1, 1, mc, 1, 1)
    return (y * acc_metrix).sum(2).numpy()

def box_process(position):
    grid_h, grid_w = position.shape[2:4]
    col, row = np.meshgrid(np.arange(0, grid_w), np.arange(0, grid_h))
    col = col.reshape(1, 1, grid_h, grid_w)
    row = row.reshape(1, 1, grid_h, grid_w)
    grid = np.concatenate((col, row), axis=1)
    stride = np.array([IMG_SIZE // grid_h, IMG_SIZE // grid_w]).reshape(1, 2, 1, 1)
    position = dfl(position)
    box_xy = grid + 0.5 - position[:, 0:2, :, :]
    box_xy2 = grid + 0.5 + position[:, 2:4, :, :]
    return np.concatenate((box_xy * stride, box_xy2 * stride), axis=1)

def nms_np(boxes, scores, thresh):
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
        w = np.maximum(0.0, xx2 - xx1 + 1e-5)
        h = np.maximum(0.0, yy2 - yy1 + 1e-5)
        ovr = (w * h) / (areas[i] + areas[order[1:]] - w * h)
        order = order[np.where(ovr <= thresh)[0] + 1]
    return keep

rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0, 0, 0]], std_values=[[255, 255, 255]], target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/yolov8s-seg.onnx') == 0
assert rknn.build(do_quantization=True,
                  dataset='/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/COCO/coco_subset_20.txt') == 0
assert rknn.init_runtime() == 0

co_img = cv2.imread('/mnt/d/rbq/RunHe/rknn_model_zoo/examples/yolov8/model/bus.jpg')
co_img = cv2.resize(co_img, (IMG_SIZE, IMG_SIZE))  # bus.jpg is 640x640 anyway
rgb = cv2.cvtColor(co_img, cv2.COLOR_BGR2RGB)
outputs = rknn.inference(inputs=[np.expand_dims(rgb, 0)])
print('num outputs:', len(outputs))

proto = outputs[-1]
print('proto shape:', proto.shape)

boxes, scores, classes = [], [], []
for i in range(3):
    b = box_process(outputs[i * 4]).transpose(0, 2, 3, 1).reshape(-1, 4)
    c = outputs[i * 4 + 1].transpose(0, 2, 3, 1).reshape(-1, 80)
    seg = outputs[i * 4 + 3].transpose(0, 2, 3, 1).reshape(-1, 32)
    conf = np.ones((b.shape[0], 1), dtype=np.float32)
    cmap = np.max(c, axis=1); cidx = np.argmax(c, axis=1)
    pos = np.where(cmap >= OBJ_THRESH)
    boxes.append(b[pos]); scores.append(cmap[pos]); classes.append(cidx[pos]); 
    if i == 0: seg0 = seg[pos]
boxes = np.concatenate(boxes); scores = np.concatenate(scores); classes = np.concatenate(classes)
keep = nms_np(boxes, scores, NMS_THRESH)
keep = sorted(keep, key=lambda k: -scores[k])[:6]
print('sim seg dets:', len(keep))
for i, k in enumerate(keep[:6]):
    x1, y1, x2, y2 = boxes[k]
    cx = min(int((x1 + x2) / 2 / 8), 79); cy = min(int((y1 + y3) / 2 / 8), 79) if False else min(int((y1 + y2) / 2 / 8), 79)
    coef = outputs[3][0, :, cy, cx]
    mask_full = sigmoid(coef @ proto.reshape(32, -1)).reshape(160, 160)
    mask_full = cv2.resize(mask_full, (IMG_SIZE, IMG_SIZE), interpolation=cv2.INTER_LINEAR)
    ys, xs = np.mgrid[0:IMG_SIZE, 0:IMG_SIZE]
    inb = (xs >= x1) & (xs < x2) & (ys >= y1) & (ys < y2)
    m = (mask_full > 0.5) & inb
    print('  %-14s %.3f mask_px=%d coef[0..3]=%s box=%s' % (
        CLASSES[classes[k]], scores[k], int(m.sum()),
        ' '.join('%.3f' % v for v in coef[:4]), [int(x1), int(y1), int(x2), int(y2)]))
