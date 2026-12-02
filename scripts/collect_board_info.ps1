$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$cmds = @(
  @('cpu', 'cat /proc/cpuinfo | head -30; nproc'),
  @('mem', 'cat /proc/meminfo | head -5'),
  @('storage', 'df -h | grep -v tmpfs | grep -v "none"'),
  @('dmi', 'cat /proc/device-tree/model 2>/dev/null; echo; cat /proc/device-tree/compatible 2>/dev/null | tr "\0" "\n" | head -8'),
  @('os', 'param get const.product.software.version; param get const.product.model; param get const.product.name; uname -a'),
  @('npu', 'ls -la /dev/rknpu /dev/dri/ 2>/dev/null; cat /sys/kernel/debug/rknpu/version 2>/dev/null; cat /proc/rknpu/version 2>/dev/null'),
  @('gpu', 'cat /sys/kernel/debug/mali0/version 2>/dev/null; ls /dev/mali0 2>/dev/null; cat /proc/device-tree/gpu@fb000000/status 2>/dev/null'),
  @('net', 'ip link show | grep -E "^[0-9]+:" ; ip addr show | grep "inet " | grep -v 127.0.0'),
  @('usb', 'lsusb 2>/dev/null | head; cat /sys/kernel/debug/usb/devices 2>/dev/null | grep -E "Product|Vendor" | head -10'),
  @('display', 'cat /sys/class/graphics/fb0/virtual_size 2>/dev/null; ls /sys/class/drm/ 2>/dev/null | head -10'),
  @('temp', 'cat /sys/class/thermal/thermal_zone*/type 2>/dev/null; cat /sys/class/thermal/thermal_zone*/temp 2>/dev/null'),
  @('freq', 'cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq 2>/dev/null; cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq 2>/dev/null; cat /sys/class/devfreq/fb000000.gpu/cur_freq 2>/dev/null')
)
foreach ($c in $cmds) {
  $p = Start-Process -FilePath $hdc -ArgumentList 'shell', $c[1] -NoNewWindow -PassThru -RedirectStandardOutput ("D:\wsl\board_" + $c[0] + ".txt") -RedirectStandardError ("D:\wsl\board_" + $c[0] + "_e.txt")
  if (-not $p.WaitForExit(30000)) { Stop-Process -Id $p.Id -Force; "[$($c[0])] TIMED OUT" }
}
'ALL DONE'
