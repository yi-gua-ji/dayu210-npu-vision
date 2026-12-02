#!/bin/bash
/opt/rknn-venv/bin/pip install -i https://pypi.tuna.tsinghua.edu.cn/simple 'setuptools<81' pycocotools 2>&1 | tail -4
/opt/rknn-venv/bin/pip show setuptools | head -3
/opt/rknn-venv/bin/python -c 'import pkg_resources; import pycocotools; print("deps OK")'
