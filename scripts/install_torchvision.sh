#!/bin/bash
set -e
/opt/rknn-venv/bin/pip install -q -i https://pypi.tuna.tsinghua.edu.cn/simple torchvision
/opt/rknn-venv/bin/python -c 'import torchvision; print("torchvision OK")'
