#!/usr/bin/env python
# P2 mAP evaluation on the rknn-toolkit2 PC simulator (no board needed).
# Usage: python eval_map.py <model.rknn> <img_folder> <anno_json> [limit]
import os, sys, argparse

RZ = '/mnt/d/rbq/RunHe/rknn_model_zoo'
sys.path.append(RZ)
sys.path.append(os.path.join(RZ, 'examples/yolov8/python'))
sys.path.append(os.path.join(RZ, 'py_utils'))

from yolov8 import post_process, coco_id_list, IMG_SIZE  # noqa
from py_utils.coco_utils import COCO_test_helper, coco_eval_with_json  # noqa
import cv2
import numpy as np
from rknn.api import RKNN

ap = argparse.ArgumentParser()
ap.add_argument('--model_path', required=True, help='source ONNX')
ap.add_argument('--img_folder', required=True)
ap.add_argument('--anno_json', required=True)
ap.add_argument('--quant', choices=['i8', 'fp'], default='i8')
ap.add_argument('--limit', type=int, default=0, help='only first N images (0=all)')
args = ap.parse_args()

# NOTE: load_rknn + simulator inference is unsupported by rknn-toolkit2;
# must load ONNX and build in the same session, then init_runtime() (no target)
rknn = RKNN(verbose=False)
rknn.config(mean_values=[[0, 0, 0]], std_values=[[255, 255, 255]], target_platform='rk3588')
if rknn.load_onnx(model=args.model_path) != 0:
    print('load_onnx failed'); sys.exit(1)
dataset = '/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/COCO/coco_subset_20.txt'
if rknn.build(do_quantization=(args.quant == 'i8'), dataset=dataset if args.quant == 'i8' else None) != 0:
    print('build failed'); sys.exit(1)
if rknn.init_runtime() != 0:
    print('init_runtime failed'); sys.exit(1)
print(f'simulator ready: quant={args.quant}')

img_list = sorted(f for f in os.listdir(args.img_folder)
                  if f.lower().endswith(('.jpg', '.jpeg', '.png')))
if args.limit > 0:
    img_list = img_list[:args.limit]
print(f'eval {len(img_list)} images with {args.model_path}')

co = COCO_test_helper(enable_letter_box=True)
for i, name in enumerate(img_list):
    src = cv2.imread(os.path.join(args.img_folder, name))
    if src is None:
        continue
    img = co.letter_box(im=src.copy(), new_shape=(IMG_SIZE[1], IMG_SIZE[0]), pad_color=(0, 0, 0))
    img = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
    outputs = rknn.inference(inputs=[img])
    boxes, classes, scores = post_process(outputs)
    if boxes is not None:
        # NOTE: add_single_record un-letterboxes internally; do NOT pre-apply
        # get_real_box (double un-letterbox destroyed box coords -> mAP~0)
        for k in range(boxes.shape[0]):
            co.add_single_record(
                image_id=int(name.split('.')[0]),
                category_id=coco_id_list[int(classes[k])],
                bbox=boxes[k],
                score=round(float(scores[k]), 5))
    if (i + 1) % 50 == 0:
        print(f'{i+1}/{len(img_list)}')

pred = os.path.basename(args.model_path).split('.')[0] + f'_sim_{args.quant}_pred.json'
co.export_to_json(pred)
print('pred json:', pred)

# NOTE: restrict imgIds to the evaluated subset, otherwise AP is diluted
# by the ~4970 un-predicted images of the full val set (mAP ~ 0.004).
from pycocotools.coco import COCO
from pycocotools.cocoeval import COCOeval
anno = COCO(args.anno_json)
pred_res = anno.loadRes(pred)
ev = COCOeval(anno, pred_res, 'bbox')
ev.params.imgIds = sorted(set(int(f.split('.')[0]) for f in img_list))
ev.evaluate()
ev.accumulate()
ev.summarize()
print(f'mAP@0.5:0.95 = {ev.stats[0]:.4f}  mAP@0.5 = {ev.stats[1]:.4f}')
rknn.release()
