$md = (Get-ChildItem 'D:\rbq\RunHe\*.md' -ErrorAction SilentlyContinue | Select-Object -First 1).FullName
$deadline = (Get-Date).AddMinutes(30)
$ok = 'DONE'
$ing = 'RUNNING'
while ((Get-Date) -lt $deadline) {
    $sdk = Get-Item D:\wsl\ohos-sdk.tar.gz -ErrorAction SilentlyContinue
    $sdkMB = if ($sdk) { [math]::Round($sdk.Length/1MB) } else { 0 }
    $sdkPct = [math]::Min(100, [math]::Round($sdkMB/2362*100))
    $sdkDone = $sdkPct -ge 100

    $mzDir = 'D:\rbq\RunHe\rknn_model_zoo'
    $mzDone = (Test-Path "$mzDir\examples")
    $mzMB = if (Test-Path $mzDir) { [math]::Round(((Get-ChildItem $mzDir -Recurse -ErrorAction SilentlyContinue | Measure-Object Length -Sum).Sum)/1MB) } else { 0 }

    $y1 = Get-Item D:\rbq\RunHe\models\yolov8n.pt -ErrorAction SilentlyContinue
    $y1MB = if ($y1) { [math]::Round($y1.Length/1MB,1) } else { 0 }
    $y1Done = $y1MB -ge 6.0

    $y2 = Get-Item D:\rbq\RunHe\models\yolov8n-seg.pt -ErrorAction SilentlyContinue
    $y2MB = if ($y2) { [math]::Round($y2.Length/1MB,1) } else { 0 }
    $y2Done = $y2MB -ge 7.5

    $c = Get-Content $md -Raw -Encoding UTF8
    $c = $c -replace '__UPDATE_TIME__', (Get-Date -Format 'HH:mm:ss')
    $c = $c -replace '__SDK_PCT__% \(__SDK_CUR__ MB\)', ($sdkPct.ToString() + '% (' + $sdkMB + ' MB)')
    $c = $c -replace '__SDK_STATUS__', $(if ($sdkDone) { $ok } else { $ing })
    $c = $c -replace '__MZ_CUR__ MB', ($mzMB.ToString() + ' MB')
    $c = $c -replace '__MZ_STATUS__', $(if ($mzDone) { $ok } else { $ing })
    $c = $c -replace '__Y1_CUR__ MB', ($y1MB.ToString() + ' MB')
    $c = $c -replace '__Y1_STATUS__', $(if ($y1Done) { $ok } else { $ing })
    $c = $c -replace '__Y2_CUR__ MB', ($y2MB.ToString() + ' MB')
    $c = $c -replace '__Y2_STATUS__', $(if ($y2Done) { $ok } else { $ing })
    Set-Content -Path $md -Value $c -Encoding UTF8

    if ($sdkDone -and $mzDone -and $y1Done -and $y2Done) { break }
    Start-Sleep -Seconds 5
}
