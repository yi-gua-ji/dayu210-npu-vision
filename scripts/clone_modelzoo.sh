#!/bin/bash
set -e
cd /mnt/d/rbq/RunHe
if [ ! -d rknn_model_zoo/examples ]; then
  rm -rf rknn_model_zoo rknn_model_zoo.zip
  for host in https://gh-proxy.com/ https://ghproxy.net/ https://ghfast.top/ https://gh.llkk.cc/ ""; do
    echo "try: ${host}codeload"
    if curl -sL --max-time 500 -o rknn_model_zoo.zip ${host}https://codeload.github.com/airockchip/rknn_model_zoo/zip/refs/heads/main; then
      if [ -s rknn_model_zoo.zip ]; then
        echo "downloaded: $(du -m rknn_model_zoo.zip) MB"
        break
      fi
    fi
  done
  unzip -q rknn_model_zoo.zip
  mv rknn_model_zoo-main rknn_model_zoo
fi
echo "--- examples ---"
ls rknn_model_zoo/examples | head -60
