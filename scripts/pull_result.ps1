$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$dir = '/data/app/el2/100/base/com.runhe.rknnvision/haps/entry/cache'
$out = "$hdc shell ls -t $dir"
$ls = & $hdc shell "ls -t $dir" 2>&1
$latest = ($ls | Where-Object { $_ -match 'result_\d+\.jpg' } | Select-Object -First 1).ToString().Trim()
if (-not $latest) { Write-Output "no result jpg found"; exit 1 }
Write-Output "pulling $latest"
& $hdc file recv "$dir/$latest" 'D:\rbq\RunHe\scripts\result_check.jpg'
