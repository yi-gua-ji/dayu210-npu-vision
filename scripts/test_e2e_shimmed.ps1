$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$B = '/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64'
# send rebuilt musl proxy
$p = Start-Process -FilePath $hdc -ArgumentList 'file','send','D:\rbq\RunHe\ohos-rknnrt-main\dist\ohos-rknnrt-arm64\lib\librknnrt.so',"$B/lib/librknnrt.so" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hcd_proxy.txt -RedirectStandardError D:\wsl\hdc_proxye.txt
if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id -Force; 'proxy send TIMED OUT'; exit 1 }
Get-Content D:\wsl\hcd_proxy.txt -ErrorAction SilentlyContinue
# run e2e bench (no LD_PRELOAD on top-level musl process)
$p2 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B && ./bin/test_e2e_bench ./mobilenetv2.rknn ./dog_224x224.rgb --no-crash-test 2>&1 | head -35" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_e2e3.txt -RedirectStandardError D:\wsl\hdc_e2e3e.txt
if ($p2.WaitForExit(180000)) { Get-Content D:\wsl\hdc_e2e3.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p2.Id -Force; 'e2e TIMED OUT' }
