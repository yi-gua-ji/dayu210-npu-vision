/*
 * CamRec: DAYU210 板载录像相机。
 * XComponent 预览 + Camera Kit NORMA_VIDEO 会话 + AVRecorder 录 MP4。
 * 大按钮开/停，文件存应用沙箱，录完显示路径供 hdc 取回。
 */
import { camera } from '@kit.CameraKit';
import { media } from '@kit.MediaKit';
import { abilityAccessCtrl, common } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { fileIo as fs } from '@kit.CoreFileKit';

@Entry
@Component
struct Index {
  @State statusText: string = '正在初始化...';
  @State recording: boolean = false;
  @State recSecs: number = 0;
  @State lastFile: string = '';
  private xcompController: XComponentController = new XComponentController();
  private camMgr: camera.CameraManager | null = null;
  private camInput: camera.CameraInput | null = null;
  private session: camera.Session | null = null;
  private previewOut: camera.PreviewOutput | null = null;
  private videoOut: camera.VideoOutput | null = null;
  private avRecorder: media.AVRecorder | null = null;
  private recFd: number = -1;
  private recPath: string = '';
  private recTimer: number = -1;
  private cameraBooted: boolean = false;
  private booting: boolean = false;
  private toggling: boolean = false;

  private ctx(): common.UIAbilityContext {
    return getContext(this) as common.UIAbilityContext;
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

  private pickBest(profiles: Array<camera.Profile>, w: number, h: number): camera.Profile | null {
    let best: camera.Profile | null = null;
    let diff = 1e9;
    for (const p of profiles) {
      const d = Math.abs(p.size.width - w) + Math.abs(p.size.height - h);
      if (d < diff) { diff = d; best = p; }
    }
    return best;
  }

  private async boot(surfaceId: string): Promise<void> {
    if (this.booting || this.cameraBooted || this.camMgr) {
      return;
    }
    this.booting = true;
    if (!await this.requestPermission()) {
      this.statusText = '未获得相机权限';
      this.booting = false;
      return;
    }
    try {
      this.camMgr = camera.getCameraManager(this.ctx());
      const cams: Array<camera.CameraDevice> = this.camMgr.getSupportedCameras();
      if (cams.length === 0) {
        this.statusText = '未找到摄像头';
        this.booting = false;
        return;
      }
      const caps: camera.CameraOutputCapability =
        this.camMgr.getSupportedOutputCapability(cams[0], camera.SceneMode.NORMAL_VIDEO);
      const preview = this.pickBest(caps.previewProfiles, 1920, 1080);
      if (!preview) {
        this.statusText = '无可用预览档位';
        this.booting = false;
        return;
      }
      this.camInput = this.camMgr.createCameraInput(cams[0]);
      await this.camInput.open();
      this.previewOut = this.camMgr.createPreviewOutput(preview, surfaceId);

      this.session = this.camMgr.createSession<camera.Session>(camera.SceneMode.NORMAL_VIDEO);
      const session = this.session;
      session.beginConfig();
      session.addInput(this.camInput);
      session.addOutput(this.previewOut);
      /* videoOutput 在开始录像时挂进会话（AVRecorder 的 surface） */
      await session.commitConfig();
      await session.start();
      this.cameraBooted = true;
      this.statusText = '就绪，点下方按钮开始录像';
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `相机启动失败: ${e.message} (code=${e.code})`;
    }
    this.booting = false;
  }

  /* —— 录像开/停 —— */
  private async startRecording(): Promise<void> {
    const camMgr = this.camMgr;
    const session = this.session;
    if (!camMgr || !session) {
      return;
    }
    const step = (msg: string): void => {
      this.statusText = msg;
      console.info(`[CamRec] ${msg}`);
    };
    try {
      step('R1: enumerate cameras...');
      const cams: Array<camera.CameraDevice> = camMgr.getSupportedCameras();
      step('R2: query video profiles...');
      const caps: camera.CameraOutputCapability =
        camMgr.getSupportedOutputCapability(cams[0], camera.SceneMode.NORMAL_VIDEO);
      const vprof = this.pickBest(caps.videoProfiles, 1920, 1080) as camera.VideoProfile;
      if (!vprof) {
        step('FAIL: no video profile supported');
        return;
      }
      step(`R3: profile ${vprof.size.width}x${vprof.size.height}`);
      this.recPath = this.ctx().filesDir +
        `/rec_${Date.now()}.mp4`;
      const file = fs.openSync(this.recPath,
        fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
      this.recFd = file.fd;
      step('R4: create AVRecorder...');
      this.avRecorder = await media.createAVRecorder();
      step('R5: prepare...');
      const cfg: media.AVRecorderConfig = {
        videoSourceType: media.VideoSourceType.VIDEO_SOURCE_TYPE_SURFACE_ES,
        url: `fd://${this.recFd}`,
        profile: {
          fileFormat: media.ContainerFormatType.CFT_MPEG_4,
          videoBitrate: 12000000,
          videoCodec: 'video/avc',
          videoFrameWidth: vprof.size.width,
          videoFrameHeight: vprof.size.height,
          videoFrameRate: 30,
        } as media.AVRecorderProfile,
      };
      await this.avRecorder.prepare(cfg);
      step('R6: get input surface...');
      const surfaceId: string = await this.avRecorder.getInputSurface();
      step('R7: create video output...');
      this.videoOut = camMgr.createVideoOutput(vprof, surfaceId);
      step('R8: attach to session...');
      session.beginConfig();
      session.addOutput(this.videoOut);
      await session.commitConfig();
      step('R9: recorder start...');
      await this.avRecorder.start();
      this.recording = true;
      this.recSecs = 0;
      this.recTimer = setInterval(() => { this.recSecs += 1; }, 1000);
      step(`RECORDING ${vprof.size.width}x${vprof.size.height}`);
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `FAIL: ${e.message} (code=${e.code})`;
      console.error(`[CamRec] startRecording failed: ${e.code} ${e.message}`);
      await this.cleanupRec();
    }
  }

  private async stopRecording(): Promise<void> {
    try {
      this.statusText = '收尾...';
      if (this.recTimer >= 0) {
        clearInterval(this.recTimer);
        this.recTimer = -1;
      }
      if (this.avRecorder) {
        await this.avRecorder.stop();
        await this.avRecorder.release();
        this.avRecorder = null;
      }
      const session = this.session;
      if (session && this.videoOut) {
        session.beginConfig();
        session.removeOutput(this.videoOut);
        await session.commitConfig();
      }
      if (this.videoOut) {
        await this.videoOut.release();
        this.videoOut = null;
      }
      if (this.recFd >= 0) {
        fs.closeSync(this.recFd);
        this.recFd = -1;
      }
      this.recording = false;
      this.lastFile = this.recPath;
      this.statusText = `已保存: ${this.recPath.split('/').pop()}`;
    } catch (err) {
      const e = err as BusinessError;
      this.statusText = `停止失败: ${e.message} (code=${e.code})`;
      this.recording = false;
      await this.cleanupRec();
    }
  }

  private async cleanupRec(): Promise<void> {
    if (this.recTimer >= 0) {
      clearInterval(this.recTimer);
      this.recTimer = -1;
    }
    try {
      if (this.avRecorder) { await this.avRecorder.release(); this.avRecorder = null; }
      const session = this.session;
      if (session && this.videoOut) {
        session.beginConfig();
        session.removeOutput(this.videoOut);
        await session.commitConfig();
      }
      if (this.videoOut) { await this.videoOut.release(); this.videoOut = null; }
      if (this.recFd >= 0) { fs.closeSync(this.recFd); this.recFd = -1; }
    } catch (e) {
      /* ignore */
    }
    this.recording = false;
  }

  private async toggle(): Promise<void> {
    if (this.toggling) {
      return;
    }
    this.toggling = true;
    if (this.recording) {
      await this.stopRecording();
    } else {
      await this.startRecording();
    }
    this.toggling = false;
  }

  private async stopCamera(): Promise<void> {
    if (this.recording) {
      await this.stopRecording();
    }
    try {
      if (this.session) {
        await this.session.release();
        this.session = null;
      }
      if (this.previewOut) { await this.previewOut.release(); this.previewOut = null; }
      if (this.camInput) { this.camInput.close(); this.camInput = null; }
      if (this.camMgr) { this.camMgr = null; }
      this.cameraBooted = false;
    } catch (err) {
      console.error('stopCamera failed');
    }
  }

  build() {
    Stack() {
      XComponent({ id: 'camrec_preview', type: XComponentType.SURFACE, controller: this.xcompController })
        .width('100%')
        .height('100%')
        .onLoad(() => {
          this.boot(this.xcompController.getXComponentSurfaceId());
        })

      Column() {
        Blank()

        /* 录制时长 + 红点 */
        Row({ space: 10 }) {
          Circle({ width: 18, height: 18 })
            .fill(this.recording ? (this.recSecs % 2 === 0 ? '#ff3b30' : '#88202010') : '#555555')
          Text(this.recording ? `${this.recSecs}s` : (this.lastFile ? this.statusText : this.statusText))
            .fontSize(18)
            .fontColor('#ffffff')
        }
        .padding(10)
        .backgroundColor('#66000000')
        .borderRadius(10)

        /* 大按钮 */
        Button(this.recording ? '停止录像' : '开始录像')
          .width('80%')
          .height(96)
          .fontSize(30)
          .fontColor('#ffffff')
          .backgroundColor(this.recording ? '#e05555' : '#22c58b')
          .margin({ bottom: 40 })
          .onClick(() => {
            this.toggle();
          })
      }
      .justifyContent(FlexAlign.End)
      .width('100%')
      .height('100%')
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#000000')
  }

  aboutToDisappear(): void {
    this.stopCamera();
  }

  onPageHide(): void {
    this.stopCamera();
  }

  onPageShow(): void {
    if (!this.cameraBooted && !this.camMgr) {
      this.boot(this.xcompController.getXComponentSurfaceId());
    }
  }
}
