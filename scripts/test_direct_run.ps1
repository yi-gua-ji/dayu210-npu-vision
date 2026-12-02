$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$B = '/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64'
$p1 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B/lib/rknn_runtime && ./ld-linux-aarch64.so.1 --library-path . $B/test_direct $B/librknnrt_232_direct.so $B/mobilenetv2.rknn 2>&1 | head -25" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_direct2.txt -RedirectStandardError D:\wsl\hdc_direct2e.txt
if ($p1.WaitForExit(60000)) { Get-Content D:\wsl\hdc_direct2.txt -ErrorAction SilentlyContinue | Out-String; Get-Content D:\wsl\hdc_direct2e.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p1.Id -Force; 'direct test TIMED OUT' }
