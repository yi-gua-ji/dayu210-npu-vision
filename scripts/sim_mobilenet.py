import numpy as np, cv2
from rknn.api import RKNN

# reproduce conv232.py build for mobilenetv2, then infer dog_224x224
MEAN = [[255*0.485, 255*0.456, 255*0.406]]
STD = [[255*0.229, 255*0.224, 255*0.225]]
rknn = RKNN(verbose=False)
rknn.config(mean_values=MEAN, std_values=STD, target_platform='rk3588')
assert rknn.load_onnx('/mnt/d/rbq/RunHe/models/mobilenetv2-12.onnx') == 0
assert rknn.build(do_quantization=True,
                  dataset='/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/imagenet/ILSVRC2012_img_val_samples/dataset_20.txt') == 0
assert rknn.init_runtime() == 0

rgb_ref = np.fromfile('/mnt/d/WSL/dog_224x224.rgb', dtype=np.uint8)
print('rgb size:', rgb_ref.size, '(expect', 224*224*3, ')')

src = None
for jpg in ['/mnt/d/rbq/RunHe/rknn_model_zoo/examples/clip/model/dog_224x224.jpg',
            '/mnt/d/rbq/RunHe/rknn_model_zoo/examples/resnet/model/dog_224x224.jpg']:
    im = cv2.imread(jpg)
    if im is None:
        continue
    print(jpg.split('/')[-4], 'shape:', im.shape)
    rgb = cv2.cvtColor(im, cv2.COLOR_BGR2RGB)
    if rgb.size == rgb_ref.size and (rgb.flatten() == rgb_ref).mean() > 0.99:
        print('MATCH source:', jpg)
        src = rgb
        break
    if src is None:
        src = rgb

src = rgb_ref.reshape(224, 224, 3)
print('using raw .rgb as input')

out = rknn.inference(inputs=[np.expand_dims(src.copy(), 0)])
o = out[0].flatten()
print('out shape:', out[0].shape, 'first8:', o[:8])
idx = np.argsort(-o)[:5]
print('SIM Top-5:', ' '.join('#%d=%.5f' % (int(i), float(o[i])) for i in idx))
