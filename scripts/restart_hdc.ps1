$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
# kill stale hdc server and restart
Get-Process hdc -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Seconds 2
$p = Start-Process -FilePath $hdc -ArgumentList 'start','-r' -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_start.txt -RedirectStandardError D:\wsl\hdc_start_err.txt
if ($p.WaitForExit(15000)) { Get-Content D:\wsl\hdc_start.txt -ErrorAction SilentlyContinue } else { Stop-Process -Id $p.Id -Force; 'start -r still running (ok)' }
# verify device
$p2 = Start-Process -FilePath $hdc -ArgumentList 'list','targets' -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_list2.txt -RedirectStandardError D:\wsl\hdc_list2_err.txt
if ($p2.WaitForExit(15000)) { Get-Content D:\wsl\hdc_list2.txt -ErrorAction SilentlyContinue } else { Stop-Process -Id $p2.Id -Force; 'list targets TIMED OUT' }
