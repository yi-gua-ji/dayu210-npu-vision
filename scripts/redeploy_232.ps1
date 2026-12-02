$hdc = 'D:\tools\hdc\toolchains\hdc.exe'
$B = '/data/local/tmp/ohos-rknnrt/ohos-rknnrt-arm64'

function Send-File($src, $dst) {
    $p = Start-Process -FilePath $hdc -ArgumentList 'file','send',$src,$dst -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_fs.txt -RedirectStandardError D:\wsl\hdc_fse.txt
    if ($p.WaitForExit(120000)) { Get-Content D:\wsl\hdc_fs.txt -ErrorAction SilentlyContinue } else { Stop-Process -Id $p.Id -Force; "SEND TIMEOUT: $src"; exit 1 }
}

Send-File 'D:\rbq\RunHe\models\librknnrt.so' "$B/lib/rknn_runtime/librknnrt.so"
Send-File 'D:\rbq\RunHe\rknn_out_232\yolov8n.rknn' "$B/yolov8n.rknn"
Send-File 'D:\rbq\RunHe\rknn_out_232\yolov8s-seg.rknn' "$B/yolov8s-seg.rknn"
Send-File 'D:\rbq\RunHe\rknn_out_232\mobilenetv2.rknn' "$B/mobilenetv2.rknn"

$p2 = Start-Process -FilePath $hdc -ArgumentList 'shell',"cd $B && ./bin/rknn_ohos_doctor ./mobilenetv2.rknn 2>&1 | tail -22" -NoNewWindow -PassThru -RedirectStandardOutput D:\wsl\hdc_doc3.txt -RedirectStandardError D:\wsl\hdc_doc3e.txt
if ($p2.WaitForExit(120000)) { Get-Content D:\wsl\hdc_doc3.txt -ErrorAction SilentlyContinue | Out-String } else { Stop-Process -Id $p2.Id -Force; 'doctor TIMED OUT' }
