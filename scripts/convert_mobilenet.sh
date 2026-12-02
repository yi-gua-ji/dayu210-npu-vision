#!/bin/bash
set -e
source /opt/rknn-venv/bin/activate
cat > /tmp/convert_mobilenet.py << 'EOF'
from rknn.api import RKNN

if __name__ == '__main__':
    rknn = RKNN(verbose=False)
    print('--> Config model')
    rknn.config(mean_values=[[255*0.485, 255*0.456, 255*0.406]],
                std_values=[[255*0.229, 255*0.224, 255*0.225]],
                target_platform='rk3588')
    print('done')
    print('--> Loading model')
    ret = rknn.load_onnx(model='/mnt/d/rbq/RunHe/models/mobilenetv2-12.onnx')
    if ret != 0:
        print('Load failed')
        exit(ret)
    print('--> Building model')
    ret = rknn.build(do_quantization=True, dataset='/mnt/d/rbq/RunHe/rknn_model_zoo/datasets/imagenet/ILSVRC2012_img_val_samples/dataset_20.txt')
    if ret != 0:
        print('Build failed')
        exit(ret)
    print('--> Export rknn model')
    ret = rknn.export_rknn('/mnt/d/rbq/RunHe/rknn_out/mobilenetv2.rknn')
    if ret != 0:
        print('Export failed')
        exit(ret)
    print('done')
EOF
python /tmp/convert_mobilenet.py
ls -la /mnt/d/rbq/RunHe/rknn_out/
