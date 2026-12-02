import os, time, glob
from datetime import datetime

md = glob.glob(r"D:\rbq\RunHe\*.md")[0]
with open(md, encoding="utf-8") as f:
    tpl = f.read()

def fsize(p):
    try:
        return os.path.getsize(p) / 1e6
    except OSError:
        return 0

deadline = time.time() + 1800
while time.time() < deadline:
    sdk = fsize(r"D:\wsl\ohos-sdk.tar.gz")
    sdk_pct = min(100, round(sdk / 2362 * 100))
    sdk_done = sdk_pct >= 100
    mz_dir = r"D:\rbq\RunHe\rknn_model_zoo"
    mz_done = os.path.isdir(os.path.join(mz_dir, "examples"))
    mz = 0
    for root, _, files in os.walk(mz_dir):
        for fn in files:
            mz += os.path.getsize(os.path.join(root, fn)) / 1e6
    y1 = fsize(r"D:\rbq\RunHe\models\yolov8n.pt")
    y1_done = y1 >= 6.0
    y2 = fsize(r"D:\rbq\RunHe\models\yolov8n-seg.pt")
    y2_done = y2 >= 7.5

    out = tpl
    out = out.replace("__UPDATE_TIME__", datetime.now().strftime("%H:%M:%S"))
    out = out.replace("__SDK_PCT__% (__SDK_CUR__ MB)", f"{sdk_pct}% ({sdk:.0f} MB)")
    out = out.replace("__SDK_STATUS__", "DONE" if sdk_done else "RUNNING")
    out = out.replace("__MZ_CUR__ MB", f"{mz:.0f} MB")
    out = out.replace("__MZ_STATUS__", "DONE" if mz_done else "RUNNING")
    out = out.replace("__Y1_CUR__ MB", f"{y1:.1f} MB")
    out = out.replace("__Y1_STATUS__", "DONE" if y1_done else "RUNNING")
    out = out.replace("__Y2_CUR__ MB", f"{y2:.1f} MB")
    out = out.replace("__Y2_STATUS__", "DONE" if y2_done else "RUNNING")

    tmp = md + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(out)
    os.replace(tmp, md)

    if sdk_done and mz_done and y1_done and y2_done:
        break
    time.sleep(5)
