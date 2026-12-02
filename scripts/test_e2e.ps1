$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$B = '/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64'
$p = Start-Process -FilePath $hdc -ArgumentList 'file','send','D:\wsl\dog_224x224.rgb',"$B/dog_224x224.rgb" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_rgb.txt -RedirectStandardError D:\wsl\hdc_rgbe.txt
if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id -Force; 'send rgb TIMED OUT'; exit 1 }
Get-Content D:\wsl\hdc_rgb.txt -ErrorAction SilentlyContinue
$p2 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B && ./bin/test_e2e_bench ./mobilenetv2.rknn ./dog_224x224.rgb --no-crash-test 2>&1 | head -30" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_e2e.txt -RedirectStandardError D:\wsl\hdc_e2ee.txt
if ($p2.WaitForExit(120000)) { Get-Content D:\wsl\hdc_e2e.txt -ErrorAction SilentlyContinue | Out-String; Get-Content D:\wsl\hdc_e2ee.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p2.Id -Force; 'e2e TIMED OUT' }
