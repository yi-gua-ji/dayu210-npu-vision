#!/bin/bash
set -e
cd /mnt/d/rbq/RunHe/ohos-rknnrt-main/dist
rm -f /mnt/d/rbq/RunHe/deploy.tar.gz
tar czf /mnt/d/rbq/RunHe/deploy.tar.gz ohos-rknnrt-arm64
cp /mnt/d/rbq/RunHe/rknn_out/yolov8n.rknn /mnt/d/rbq/RunHe/rknn_out/yolov8s-seg.rknn /mnt/d/rbq/RunHe/rknn_out/mobilenetv2.rknn ohos-rknnrt-arm64/ 2>/dev/null || true
# rebuild tar with models included
rm -f /mnt/d/rbq/RunHe/deploy.tar.gz
tar czf /mnt/d/rbq/RunHe/deploy.tar.gz ohos-rknnrt-arm64
ls -la /mnt/d/rbq/RunHe/deploy.tar.gz
