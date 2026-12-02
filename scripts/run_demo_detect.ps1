$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$B = '/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64'
function Send-File($src, $dst) {
    $p = Start-Process -FilePath $hdc -ArgumentList 'file','send',$src,$dst -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_d.txt -RedirectStandardError D:\wsl\hdc_de.txt
    if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id -Force; "SEND TIMEOUT: $src"; exit 1 }
}
Send-File 'D:\rbq\RunHe\demo\demo' "$B/demo"
Send-File 'D:\rbq\RunHe\rknn_model_zoo\examples\yolov8\model\bus.jpg' "$B/bus.jpg"
Send-File 'D:\rbq\RunHe\rknn_model_zoo\examples\mobilenet\model\bell.jpg' "$B/bell.jpg"
Send-File 'D:\rbq\RunHe\rknn_model_zoo\examples\mobilenet\model\synset.txt' "$B/synset.txt"

$p2 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B && chmod +x demo && ./demo detect ./yolov8n.rknn ./bus.jpg ./out_detect.jpg 2>&1 | tail -15" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_demo1.txt -RedirectStandardError D:\wsl\hdc_demo1e.txt
if ($p2.WaitForExit(180000)) { Get-Content D:\wsl\hdc_demo1.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p2.Id -Force; 'detect demo TIMED OUT' }
