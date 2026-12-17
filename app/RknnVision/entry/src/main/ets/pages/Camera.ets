/*
 * RknnVision real-time camera mode: XComponent preview + ImageReceiver NV21
 * frames -> NPU inference (face/hand) -> Canvas overlay of normalized results.
 * Inference is throttled to one frame in flight; skipped frames just release.
 */
import { router } from '@kit.ArkUI';
import { common } from '@kit.AbilityKit';
import { abilityAccessCtrl, Permissions } from '@kit.AbilityKit';
import { camera } from '@kit.CameraKit';
import { image } from '@kit.ImageKit';
import { BusinessError } from '@kit.BasicServicesKit';
import rknn from 'libohos_rknn_napi.so';

const MODE_NAMES: string[] = ['人脸检测', '手部关键点', '火焰检测'];

@Entry
@Component
struct CameraPage {
  @State mode: number = 3;
  @State statusText: string = '正在初始化...';
  @State running: boolean = false;
  @State fireAlarm: boolean = false;
  private fireRecent: boolean[] = [];
  private xcompController: XComponentController = new XComponentController();
  private canvasSettings: RenderingContextSettings = new RenderingContextSettings(true);
  private canvasCtx: CanvasRenderingContext2D = new CanvasRenderingContext2D(this.canvasSettings);
  private bridgeOk: boolean = false;
  private handles: Map<number, number> = new Map();
  private camMgr: camera.CameraManager | null = null;
  private camInput: camera.CameraInput | null = null;
  private session: camera.Session | null = null;
  private previewOut: camera.PreviewOutput | null = null;
  private frameOut: camera.PreviewOutput | null = null;
  private receiver: image.ImageReceiver | null = null;
  private busy: boolean = false;
  private frameW: number = 0;
  private frameH: number = 0;
  private overlayW: number = 0;
  private overlayH: number = 0;
  private cameraBooted: boolean = false;
  private booting: boolean = false;

  private ctx(): common.UIAbilityContext {
    return getContext(this) as common.UIAbilityContext;
  }

  private async ensureBridge(): Promise<boolean> {
    if (this.bridgeOk && rknn.ping().ok) {
      return true;
    }
    rknn.configure({ daemonSocket: '/data/storage/el2/base/haps/entry/files/rknn_bridge.sock' });
    if (rknn.ping().ok) {
      this.bridgeOk = true;
      return true;
    }
    this.statusText = 'NPU 桥接失败：请在 hdc shell 中启动 rknn_daemon';
    return false;
  }

  private async ensureModel(mode: number): Promise<number> {
    if (this.handles.has(mode)) {
      return this.handles.get(mode)!;
    }
    const files: string[] = ['RetinaFace.rknn', 'hand_detector_fp16.rknn', 'fire_p2.rknn'];
    const resMgr = this.ctx().resourceManager;
    const modelBytes: Uint8Array = await resMgr.getRawFileContent(files[mode - 3]);
    const h = rknn.loadModel(modelBytes.buffer as ArrayBuffer);
    this.handles.set(mode, h);
    return h;
  }

  private async ensureHandLmk(): Promise<number> {
    if (this.handles.has(100)) {
      return this.handles.get(100)!;
    }
    const resMgr = this.ctx().resourceManager;
    const modelBytes: Uint8Array = await resMgr.getRawFileContent('hand_landmarks_fp16.rknn');
    const h = rknn.loadModel(modelBytes.buffer as ArrayBuffer);
    this.handles.set(100, h);
    return h;
  }

  private async requestPermission(): Promise<boolean> {
    try {
      const atMgr = abilityAccessCtrl.createAtManager();
      const res = await atMgr.requestPermissionsFromUser(this.ctx(), ['ohos.permission.CAMERA']);
      return res.authResults.every((r: number) => r === 0);
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `权限请求失败: ${e.message}`;
      return false;
    }
  }

  private async startCamera(surfaceId: string): Promise<void> {
    this.camMgr = camera.getCameraManager(this.ctx());
    const cams: Array<camera.CameraDevice> = this.camMgr.getSupportedCameras();
    if (cams.length === 0) {
      this.statusText = '未找到摄像头';
      return;
    }
    const caps: camera.CameraOutputCapability =
      this.camMgr.getSupportedOutputCapability(cams[0], camera.SceneMode.NORMAL_PHOTO);
    // pick a preview profile close to 640x480 for both display and frames
    let best: camera.Profile | null = null;
    let bestDiff = 1e9;
    for (const p of caps.previewProfiles) {
      const diff = Math.abs(p.size.width - 640) + Math.abs(p.size.height - 480);
      if (diff < bestDiff) { bestDiff = diff; best = p; }
    }
    if (!best) {
      this.statusText = '摄像头无可用预览档位';
      return;
    }
    this.frameW = best.size.width;
    this.frameH = best.size.height;
    this.receiver = image.createImageReceiver({ width: this.frameW, height: this.frameH }, 2000, 4); /* JPEG full-buffer component */
    const recvId: string = await this.receiver.getReceivingSurfaceId();

    this.camInput = this.camMgr.createCameraInput(cams[0]);
    await this.camInput.open();
    this.previewOut = this.camMgr.createPreviewOutput(best, surfaceId);
    this.frameOut = this.camMgr.createPreviewOutput(best, recvId);

    this.session = this.camMgr.createSession<camera.Session>(camera.SceneMode.NORMAL_PHOTO);
    this.receiver.on('imageArrival', () => {
      this.consumeFrame();
    });

    const session = this.session;
    session.beginConfig();
    session.addInput(this.camInput);
    session.addOutput(this.previewOut);
    session.addOutput(this.frameOut);
    await session.commitConfig();
    await session.start();
    this.statusText = `实时模式运行中（${this.frameW}x${this.frameH}）`;
  }

  private async consumeFrame(): Promise<void> {
    const recv = this.receiver;
    if (!recv) {
      return;
    }
    let img: image.Image | null = null;
    try {
      img = await recv.readNextImage();
      // NV21 full frame lives in the Y component on this platform
      const comp: image.Component = await img.getComponent(image.ComponentType.JPEG);
      const buf: ArrayBuffer = comp.byteBuffer;
      const fullLen = buf.byteLength;
      if (!this.busy && buf.byteLength >= this.frameW * this.frameH) {
        this.busy = true;
        const copy: ArrayBuffer = buf.slice(0, fullLen);
        img.release();
        img = null;
        await this.inferFrame(copy);
        this.busy = false;
      }
    } catch (err) {
      const e = err as BusinessError;
      console.error(`consumeFrame failed: ${e.code} ${e.message}`);
    } finally {
      if (img) {
        img.release();
      }
    }
  }

  private async inferFrame(nv21: ArrayBuffer): Promise<void> {
    try {
      if (!await this.ensureBridge()) {
        return;
      }
      const h = await this.ensureModel(this.mode);
      let result: rknn.FrameResult;
      if (this.mode === 4) {
        const h2 = await this.ensureHandLmk();
        result = await rknn.runFrameAsync(h, this.mode, nv21, this.frameW, this.frameH, h2);
      } else {
        result = await rknn.runFrameAsync(h, this.mode, nv21, this.frameW, this.frameH);
      }
      /* 火焰检测: 1 秒滑动窗内 ≥80% 帧有火才报警（滤单帧误检） */
      if (this.mode === 5) {
        const fire = result.rects.length >= 4;
        this.fireRecent.push(fire);
        if (this.fireRecent.length > 10) {
          this.fireRecent.shift();
        }
        const n = this.fireRecent.length;
        const frac = this.fireRecent.filter((f: boolean) => f).length / n;
        this.fireAlarm = n >= 5 && frac >= 0.5;
      }
      this.drawOverlay(result.rects, result.points);
      this.statusText = `${MODE_NAMES[this.mode - 3]} ${result.elapsedMs.toFixed(0)}ms ${result.text}` +
        (this.mode === 5 ? (this.fireAlarm ? ' ⚠️ 有火焰!' : '') : '');
    } catch (err) {
      const e = err as BusinessError;
      console.error(`inferFrame failed: ${e.code} ${e.message}`);
    }
  }

  private drawOverlay(rects: number[], points: number[]): void {
    const c = this.canvasCtx;
    c.clearRect(0, 0, this.overlayW, this.overlayH);
    c.lineWidth = 2;
    c.strokeStyle = this.mode === 5 ? '#ff3333' : '#00ff66';
    for (let i = 0; i + 3 < rects.length; i += 4) {
      let x1 = rects[i] * this.overlayW;
      let x2 = rects[i + 2] * this.overlayW;
      const y = rects[i + 1] * this.overlayH;
      const h = (rects[i + 3] - rects[i + 1]) * this.overlayH;
      if (this.mode === 5) {
        /* 预览画面是镜像显示的, 火焰框做水平翻转补偿 */
        const mx1 = this.overlayW - x2;
        const mx2 = this.overlayW - x1;
        x1 = mx1;
        x2 = mx2;
      }
      c.strokeRect(x1, y, x2 - x1, h);
    }
    c.fillStyle = '#2f8cff';
    const nPts = points.length / 2;
    for (let i = 0; i < nPts; i++) {
      const x = points[i * 2] * this.overlayW;
      const y = points[i * 2 + 1] * this.overlayH;
      c.beginPath();
      c.arc(x, y, 4, 0, Math.PI * 2);
      c.fill();
    }
    if (this.mode === 5 && this.fireAlarm) {
      c.fillStyle = '#ff2222';
      c.font = 'bold 28px sans-serif';
      c.fillText('⚠ 有火焰', 12, 40);
    }
  }

  private async stopCamera(): Promise<void> {
    this.busy = false;
    try {
      if (this.receiver) {
        this.receiver.off('imageArrival');
        await this.receiver.release();
        this.receiver = null;
      }
      if (this.session) {
        await this.session.release();
        this.session = null;
      }
      if (this.previewOut) { await this.previewOut.release(); this.previewOut = null; }
      if (this.frameOut) { await this.frameOut.release(); this.frameOut = null; }
      if (this.camInput) { this.camInput.close(); this.camInput = null; }
      if (this.camMgr) { this.camMgr = null; }
    } catch (err) {
      console.error('stopCamera failed');
    }
  }

  build() {
    Stack() {
      XComponent({ id: 'rknn_preview', type: XComponentType.SURFACE, controller: this.xcompController })
        .width('100%')
        .height('100%')
        .onLoad(() => {
          // fires on first mount AND when the surface is recreated after
          // backgrounding — restart the camera whenever it fires
          this.boot(this.xcompController.getXComponentSurfaceId());
        })

      Canvas(this.canvasCtx)
        .width('100%')
        .height('100%')
        .hitTestBehavior(HitTestMode.None)
        .onAreaChange((_old: Area, newArea: Area) => {
          this.overlayW = newArea.width as number;
          this.overlayH = newArea.height as number;
        })

      Column({ space: 8 }) {
        Row({ space: 8 }) {
          ForEach(MODE_NAMES, (name: string, idx: number) => {
            Button(name)
              .fontSize(15)
              .backgroundColor(this.mode === idx + 3 ? '#1677ff' : '#555555')
              .onClick(() => {
                this.mode = idx + 3;
              })
          }, (name: string) => name)
        }

        Text(this.statusText)
          .fontSize(13)
          .fontColor('#eeeeee')
          .maxLines(2)
          .padding(6)
          .backgroundColor('#66000000')
          .borderRadius(6)

        Button('返回')
          .fontSize(15)
          .backgroundColor('#aa333333')
          .onClick(() => {
            router.back();
          })
      }
      .alignItems(HorizontalAlign.Center)
      .justifyContent(FlexAlign.End)
      .padding(12)
      .width('100%')
      .height('100%')
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#000000')
  }

  private async boot(surfaceId: string): Promise<void> {
    if (this.booting || this.cameraBooted || this.camMgr) {
      return; /* already running or starting */
    }
    this.booting = true;
    if (!await this.requestPermission()) {
      this.statusText = '未获得相机权限';
      this.booting = false;
      return;
    }
    if (!await this.ensureBridge()) {
      this.booting = false;
      return;
    }
    try {
      await this.startCamera(surfaceId);
      this.cameraBooted = true;
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `相机启动失败: ${e.message} (code=${e.code})`;
    }
    this.booting = false;
  }

  aboutToDisappear(): void {
    this.stopCamera();
  }

  onPageHide(): void {
    this.stopCamera();
    this.cameraBooted = false; /* allow restart on next onLoad/onPageShow */
  }
  onPageShow(): void {
    /* return from background: XComponent.onLoad may not re-fire if the
     * surface survived, so restart explicitly */
    if (!this.cameraBooted && !this.camMgr) {
      this.boot(this.xcompController.getXComponentSurfaceId());
    }
  }
}
