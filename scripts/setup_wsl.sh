#!/bin/bash
set -e
python3 -m venv /opt/rknn-venv
/opt/rknn-venv/bin/pip install -q -i https://pypi.tuna.tsinghua.edu.cn/simple rknn-toolkit2
/opt/rknn-venv/bin/python -c 'from rknn.api import RKNN; print("rknn-toolkit2 OK")'
