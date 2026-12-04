#!/bin/sh
set -e
# install rknn_daemon autostart service into /system/etc
mount -o remount,rw /
cp /data/local/tmp/init.rknn.cfg /system/etc/init.rknn.cfg
chmod 0644 /system/etc/init.rknn.cfg
mount -o remount,ro /
sync
echo "installed: $(ls -la /system/etc/init.rknn.cfg)"
