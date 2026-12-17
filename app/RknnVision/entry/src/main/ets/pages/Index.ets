/*
 * RknnVision: on-board image inference demo for DAYU210 (RK3588 NPU).
 * Pick a photo -> run detect/seg/cls on NPU -> show annotated JPEG + text.
 * All heavy work (letterbox, postprocess, draw, JPEG encode) is native C++.
 */
import { router } from '@kit.ArkUI';
import { common } from '@kit.AbilityKit';
import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { image } from '@kit.ImageKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { BusinessError } from '@kit.BasicServicesKit';
import rknn from 'libohos_rknn_napi.so';

const MODEL_FILES: string[] = ['yolov8n.rknn', 'yolov8s-seg.rknn', 'mobilenetv2.rknn', 'RetinaFace.rknn', 'hand_detector_fp16.rknn', 'fire_p2.rknn'];
const HAND_LMK_FILE: string = 'hand_landmarks_fp16.rknn';
const MODE_NAMES: string[] = ['目标检测', '图像分割', '分类识别', '人脸检测', '手部关键点', '火焰检测'];

@Entry
@Component
struct Index {
  @State mode: number = 0;
  @State statusText: string = '选择图片后点击运行';
  @State resultText: string = '';
  @State srcUri: string = '';
  @State resultUri: string = '';
  @State running: boolean = false;
  private bridgeOk: boolean = false;
  private handles: Map<number, number> = new Map();
  private synsetReady: boolean = false;

  private ctx(): common.UIAbilityContext {
    return getContext(this) as common.UIAbilityContext;
  }

  private async ensureBridge(): Promise<boolean> {
    // daemon socket mode: socket file is created by the root daemon at the real
    // bundle path; the app reaches it through its sandbox bind mount
    // (/data/storage/el2/base -> /data/app/el2/100/base/<bundle>).
    // NOTE: must NOT re-configure on every run — configure() resets the bridge
    // and reconnecting makes the daemon fork a fresh worker, invalidating all
    // previously loaded model contexts (-7 CTX_INVALID).
    if (this.bridgeOk && rknn.ping().ok) {
      return true;
    }
    rknn.configure({ daemonSocket: '/data/storage/el2/base/haps/entry/files/rknn_bridge.sock' });
    if (rknn.ping().ok) {
      this.bridgeOk = true;
      return true;
    }
    this.bridgeOk = false;
    this.statusText = 'NPU 桥接失败：请在 hdc shell 中启动 rknn_daemon';
    return false;
  }

  private async ensureModel(mode: number): Promise<number> {
    if (this.handles.has(mode)) {
      return this.handles.get(mode)!;
    }
    const resMgr = this.ctx().resourceManager;
    const modelBytes: Uint8Array = await resMgr.getRawFileContent(MODEL_FILES[mode]);
    const h = rknn.loadModel(modelBytes.buffer as ArrayBuffer);
    this.handles.set(mode, h);
    if (!this.synsetReady) {
      const synBytes: Uint8Array = await resMgr.getRawFileContent('synset.txt');
      rknn.setSynset(synBytes.buffer as ArrayBuffer);
      this.synsetReady = true;
    }
    return h;
  }

  private async ensureHandLmk(): Promise<number> {
    if (this.handles.has(100)) {
      return this.handles.get(100)!;
    }
    const resMgr = this.ctx().resourceManager;
    const modelBytes: Uint8Array = await resMgr.getRawFileContent(HAND_LMK_FILE);
    const h = rknn.loadModel(modelBytes.buffer as ArrayBuffer);
    this.handles.set(100, h);
    return h;
  }

  private async pickImage(): Promise<void> {
    try {
      const picker = new photoAccessHelper.PhotoViewPicker();
      const res = await picker.select({
        MIMEType: photoAccessHelper.PhotoViewMIMETypes.IMAGE_TYPE,
        maxSelectNumber: 1
      });
      if (res.photoUris.length > 0) {
        this.srcUri = res.photoUris[0];
        this.resultUri = '';
        this.resultText = '';
        this.statusText = `已选择图片，模式：${MODE_NAMES[this.mode]}`;
      }
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `选图失败: ${e.message}`;
    }
  }

  private async readJpegBytes(): Promise<ArrayBuffer> {
    // Read raw bytes straight from the picked URI. stb_image in vision_core
    // decodes jpeg/png/bmp/webp/gif natively, so no re-encode is needed.
    // (ImagePacker.packToData threw 401 on this board for media URIs.)
    const f = fs.openSync(this.srcUri, fs.OpenMode.READ_ONLY);
    const st = fs.statSync(f.fd);
    const buf = new ArrayBuffer(st.size);
    fs.readSync(f.fd, buf);
    fs.closeSync(f.fd);
    return buf;
  }

  private async runInference(): Promise<void> {
    if (this.running) {
      return;
    }
    if (this.srcUri === '') {
      this.statusText = '请先选择图片';
      return;
    }
    this.running = true;
    this.resultText = '';
    this.statusText = '正在运行 NPU 推理...';
    try {
      if (!await this.ensureBridge()) {
        return;
      }
      const h = await this.ensureModel(this.mode);
      const jpegBytes = await this.readJpegBytes();
      let result: rknn.VisionResult;
      if (this.mode === 4) {
        const h2 = await this.ensureHandLmk();
        result = await rknn.runVisionAsync(h, this.mode, jpegBytes, h2);
      } else {
        result = await rknn.runVisionAsync(h, this.mode, jpegBytes);
      }

      const outPath = `${this.ctx().cacheDir}/result_${Date.now()}.jpg`;
      const f = fs.openSync(outPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | 0o1000);
      fs.writeSync(f.fd, result.jpeg);
      fs.closeSync(f.fd);

      this.resultUri = 'file://' + outPath;
      this.resultText = result.text;
      this.statusText = `${MODE_NAMES[this.mode]}完成，耗时 ${result.elapsedMs.toFixed(0)} ms`;
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `推理失败: ${e.message} (code=${e.code})`;
      console.error(`runInference failed: code=${e.code} msg=${e.message} stack=${e.stack ?? ''}`);
    } finally {
      this.running = false;
    }
  }

  build() {
    Column({ space: 12 }) {
      Text('DAYU210 NPU 视觉演示')
        .fontSize(24)
        .fontWeight(FontWeight.Bold)
        .width('100%')
        .textAlign(TextAlign.Center)

      Row({ space: 8 }) {
        ForEach(MODE_NAMES, (name: string, idx: number) => {
          Button(name)
            .fontSize(15)
            .backgroundColor(this.mode === idx ? '#1677ff' : '#888888')
            .onClick(() => {
              this.mode = idx;
            })
        }, (name: string) => name)
      }
      .justifyContent(FlexAlign.Center)
      .width('100%')

      Stack() {
        if (this.resultUri !== '') {
          Image(this.resultUri)
            .objectFit(ImageFit.Contain)
            .width('100%')
            .height('100%')
        } else if (this.srcUri !== '') {
          Image(this.srcUri)
            .objectFit(ImageFit.Contain)
            .width('100%')
            .height('100%')
        } else {
          Text('点击下方"选择图片"')
            .fontSize(16)
            .fontColor('#999999')
        }
      }
      .layoutWeight(1)
      .width('100%')
      .backgroundColor('#101010')
      .borderRadius(12)

      if (this.resultText !== '') {
        Text(this.resultText)
          .fontSize(14)
          .fontColor('#00e0ff')
          .width('100%')
          .padding(8)
          .backgroundColor('#1a1a2e')
          .borderRadius(8)
      }

      Row({ space: 12 }) {
        Button('选择图片')
          .fontSize(17)
          .layoutWeight(1)
          .onClick(() => {
            this.pickImage();
          })
        Button(this.running ? '运行中...' : '运行 NPU 推理')
          .fontSize(17)
          .layoutWeight(1)
          .backgroundColor(this.running ? '#555555' : '#e63946')
          .enabled(!this.running)
          .onClick(() => {
            this.runInference();
          })
      }
      .width('100%')

      Button('📷 摄像头实时模式')
        .fontSize(16)
        .width('100%')
        .backgroundColor('#2a9d8f')
        .onClick(() => {
          router.pushUrl({ url: 'pages/Camera' });
        })

      Text(this.statusText)
        .fontSize(13)
        .fontColor('#888888')
        .width('100%')
    }
    .padding(16)
    .width('100%')
    .height('100%')
    .backgroundColor('#0d0d1a')
  }
}
