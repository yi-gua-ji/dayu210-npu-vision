$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$p = Start-Process -FilePath $hdc -ArgumentList 'shell','mkdir -p /data/local/tmp/ohos-rknnrt' -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_m.txt -RedirectStandardError D:\wsl\hdc_me.txt
if (-not $p.WaitForExit(20000)) { Stop-Process -Id $p.Id -Force; 'mkdir TIMED OUT'; exit 1 }
Get-Content D:\wsl\hdc_m.txt -ErrorAction SilentlyContinue
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$p2 = Start-Process -FilePath $hdc -ArgumentList 'file','send','D:\rbq\RunHe\deploy.tar.gz','/data/local/tmp/ohos-rknnrt/deploy.tar.gz' -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_s.txt -RedirectStandardError D:\wsl\hdc_se.txt
if ($p2.WaitForExit(120000)) {
    $sw.Stop()
    "send deploy.tar.gz: OK in $($sw.ElapsedMilliseconds) ms"
    Get-Content D:\wsl\hdc_s.txt -ErrorAction SilentlyContinue
    Get-Content D:\wsl\hdc_se.txt -ErrorAction SilentlyContinue
} else { Stop-Process -Id $p2.Id -Force; 'send deploy TIMED OUT' }
