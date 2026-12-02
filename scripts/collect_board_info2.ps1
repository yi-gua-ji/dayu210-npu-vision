$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$cmds = @(
  @('cpu4', 'cat /proc/cpuinfo | grep -A6 "processor\t: 4"; cat /proc/cpuinfo | grep -c processor; cat /proc/cpuinfo | grep "CPU part" | sort -u'),
  @('net2', 'ifconfig 2>/dev/null | grep -E "eth|wlan|inet |HWaddr|flags" | head -20'),
  @('wifi', 'ls /sys/class/net/ 2>/dev/null; cat /proc/device-tree/wireless-wlan/status 2>/dev/null; ls /vendor/etc/wifi 2>/dev/null | head -3'),
  @('bluetooth', 'ls /dev/tty* 2>/dev/null | grep -i -E "mfi|uart" | head; param get persist.bluetooth.enable 2>/dev/null'),
  @('codec', 'cat /proc/device-tree/model 2>/dev/null; echo; ls /dev/snd 2>/dev/null | head'),
  @('emmc', 'cat /proc/device-tree/sdhci@fe2e0000/status 2>/dev/null; ls -la /dev/block/mmcblk0 2>/dev/null; cat /sys/block/mmcblk0/size 2>/dev/null'),
  @('pcie', 'ls /proc/device-tree/ | grep -i pcie; cat /sys/class/pci_dev 2>/dev/null'),
  @('gopufreq', 'cat /sys/class/devfreq/fb000000.gpu/available_frequencies 2>/dev/null; cat /sys/class/devfreq/fb000000.gpu/governor 2>/dev/null'),
  @('npufreq', 'cat /sys/class/devfreq/rknpu/available_frequencies 2>/dev/null; cat /sys/class/devfreq/rknpu/cur_freq 2>/dev/null')
)
foreach ($c in $cmds) {
  $p = Start-Process -FilePath $hdc -ArgumentList 'shell', $c[1] -NoNewWindow -PassThru -RedirectStandardOutput ("D:\wsl\board2_" + $c[0] + ".txt") -RedirectStandardError ("D:\wsl\board2_" + $c[0] + "_e.txt")
  if (-not $p.WaitForExit(30000)) { Stop-Process -Id $p.Id -Force; "[$($c[0])] TIMED OUT" }
}
'ALL DONE'
