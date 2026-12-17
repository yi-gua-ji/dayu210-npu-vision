#!/bin/sh
echo "== cfg on system:"; cat /system/etc/init.rknn.cfg
echo "== script exists:"; ls -la /data/local/tmp/start_rknn_daemon.sh
echo "== manual fg test (3s timeout):"
timeout 3 sh /data/local/tmp/start_rknn_daemon.sh fg &
sleep 2
ps -ef | grep rknn_worker | grep -v grep | head -2
ls -la /data/app/el2/100/base/com.runhe.rknnvision/haps/entry/files/rknn_bridge.sock
wait
echo "== param:"; param get startup.service.ctl.rknn_daemon
