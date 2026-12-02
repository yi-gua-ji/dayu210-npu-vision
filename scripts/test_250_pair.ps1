$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$B = '/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64'
# send 2.5.0 runtime and 2.5.0-built yolov8n model
foreach ($pair in @(@('D:\rbq\RunHe\models\librknnrt-2.5.0.so',"$B/librknnrt_250_direct.so"), @('D:\rbq\RunHe\rknn_out\yolov8n.rknn',"$B/yolov8n_250.rknn"))) {
    $p = Start-Process -FilePath $hdc -ArgumentList 'file','send',$pair[0],$pair[1] -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_250.txt -RedirectStandardError D:\wsl\hdc_250e.txt
    if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id -Force; "send $pair TIMED OUT"; exit 1 }
}
# test 2.5.0 runtime + 2.5.0 model
$p1 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B/lib/rknn_runtime && ./ld-linux-aarch64.so.1 --library-path . $B/test_direct $B/librknnrt_250_direct.so $B/yolov8n_250.rknn 2>&1 | head -15" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_d250.txt -RedirectStandardError D:\wsl\hdc_d250e.txt
if ($p1.WaitForExit(60000)) { '--- 2.5.0 runtime + 2.5.0 model ---'; Get-Content D:\wsl\hdc_d250.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p1.Id -Force; 'test TIMED OUT' }
# test 2.5.0 runtime + 2.3.2 model (backward compat)
$p2 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B/lib/rknn_runtime && ./ld-linux-aarch64.so.1 --library-path . $B/test_direct $B/librknnrt_250_direct.so $B/mobilenetv2.rknn 2>&1 | head -15" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_d250b.txt -RedirectStandardError D:\wsl\hdc_d250be.txt
if ($p2.WaitForExit(60000)) { '--- 2.5.0 runtime + 2.3.2 model ---'; Get-Content D:\wsl\hdc_d250b.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p2.Id -Force; 'test2 TIMED OUT' }
