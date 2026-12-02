$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
# 1. test shell responsiveness
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath $hdc -ArgumentList 'shell','echo ok' -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_t1.txt -RedirectStandardError D:\wsl\hdc_t1e.txt
if ($p.WaitForExit(20000)) { $sw.Stop(); "shell echo: OK ($($sw.ElapsedMilliseconds) ms): $(Get-Content D:\wsl\hdc_t1.txt)" } else { Stop-Process -Id $p.Id -Force; "shell echo: TIMED OUT" }

# 2. create 4MB test file and time the send
$src = 'D:\wsl\test_4mb.bin'
$buf = New-Object byte[] (4MB)
(New-Object Random).NextBytes($buf)
[IO.File]::WriteAllBytes($src, $buf)
$sw.Restart()
$p2 = Start-Process -FilePath $hdc -ArgumentList 'file','send',$src,'/data/local/tmp/test_4mb.bin' -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_t2.txt -RedirectStandardError D:\wsl\hdc_t2e.txt
if ($p2.WaitForExit(60000)) {
    $sw.Stop()
    $mbps = [math]::Round(4 / ($sw.ElapsedMilliseconds/1000), 2)
    "send 4MB: OK in $($sw.ElapsedMilliseconds) ms => $mbps MB/s"
    Get-Content D:\wsl\hdc_t2.txt -ErrorAction SilentlyContinue
} else {
    Stop-Process -Id $p2.Id -Force
    "send 4MB: TIMED OUT (60s) => < 0.07 MB/s, effectively hung"
}
