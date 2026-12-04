#!/bin/sh
set -e
mount -o remount,rw /
# add import entry after the "import" : [ line (only if not already there)
if ! grep -q "init.rknn.cfg" /etc/init.cfg; then
  sed -i 's|"import" : \[|"import" : [\n            "/system/etc/init.rknn.cfg",|' /etc/init.cfg
  sync
  echo ADDED
else
  echo ALREADY_PRESENT
fi
grep -A4 '"import"' /etc/init.cfg | head -6
mount -o remount,ro /
sync
