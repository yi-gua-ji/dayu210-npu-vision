if (!("finalizeConstruction" in ViewPU.prototype)) {
    Reflect.set(ViewPU.prototype, "finalizeConstruction", () => { });
}
interface Index_Params {
    statusText?: string;
    recording?: boolean;
    recSecs?: number;
    lastFile?: string;
    xcompController?: XComponentController;
    camMgr?: camera.CameraManager | null;
    camInput?: camera.CameraInput | null;
    session?: camera.Session | null;
    previewOut?: camera.PreviewOutput | null;
    videoOut?: camera.VideoOutput | null;
    avRecorder?: media.AVRecorder | null;
    recFd?: number;
    recPath?: string;
    recTimer?: number;
    cameraBooted?: boolean;
    booting?: boolean;
    toggling?: boolean;
}
import camera from "@ohos:multimedia.camera";
import media from "@ohos:multimedia.media";
import abilityAccessCtrl from "@ohos:abilityAccessCtrl";
import type common from "@ohos:app.ability.common";
import type { BusinessError } from "@ohos:base";
import fs from "@ohos:file.fs";
class Index extends ViewPU {
    constructor(parent, params, __localStorage, elmtId = -1, paramsLambda = undefined, extraInfo) {
        super(parent, __localStorage, elmtId, extraInfo);
        if (typeof paramsLambda === "function") {
            this.paramsGenerator_ = paramsLambda;
        }
        this.__statusText = new ObservedPropertySimplePU('正在初始化...', this, "statusText");
        this.__recording = new ObservedPropertySimplePU(false, this, "recording");
        this.__recSecs = new ObservedPropertySimplePU(0, this, "recSecs");
        this.__lastFile = new ObservedPropertySimplePU('', this, "lastFile");
        this.xcompController = new XComponentController();
        this.camMgr = null;
        this.camInput = null;
        this.session = null;
        this.previewOut = null;
        this.videoOut = null;
        this.avRecorder = null;
        this.recFd = -1;
        this.recPath = '';
        this.recTimer = -1;
        this.cameraBooted = false;
        this.booting = false;
        this.toggling = false;
        this.setInitiallyProvidedValue(params);
        this.finalizeConstruction();
    }
    setInitiallyProvidedValue(params: Index_Params) {
        if (params.statusText !== undefined) {
            this.statusText = params.statusText;
        }
        if (params.recording !== undefined) {
            this.recording = params.recording;
        }
        if (params.recSecs !== undefined) {
            this.recSecs = params.recSecs;
        }
        if (params.lastFile !== undefined) {
            this.lastFile = params.lastFile;
        }
        if (params.xcompController !== undefined) {
            this.xcompController = params.xcompController;
        }
        if (params.camMgr !== undefined) {
            this.camMgr = params.camMgr;
        }
        if (params.camInput !== undefined) {
            this.camInput = params.camInput;
        }
        if (params.session !== undefined) {
            this.session = params.session;
        }
        if (params.previewOut !== undefined) {
            this.previewOut = params.previewOut;
        }
        if (params.videoOut !== undefined) {
            this.videoOut = params.videoOut;
        }
        if (params.avRecorder !== undefined) {
            this.avRecorder = params.avRecorder;
        }
        if (params.recFd !== undefined) {
            this.recFd = params.recFd;
        }
        if (params.recPath !== undefined) {
            this.recPath = params.recPath;
        }
        if (params.recTimer !== undefined) {
            this.recTimer = params.recTimer;
        }
        if (params.cameraBooted !== undefined) {
            this.cameraBooted = params.cameraBooted;
        }
        if (params.booting !== undefined) {
            this.booting = params.booting;
        }
        if (params.toggling !== undefined) {
            this.toggling = params.toggling;
        }
    }
    updateStateVars(params: Index_Params) {
    }
    purgeVariableDependenciesOnElmtId(rmElmtId) {
        this.__statusText.purgeDependencyOnElmtId(rmElmtId);
        this.__recording.purgeDependencyOnElmtId(rmElmtId);
        this.__recSecs.purgeDependencyOnElmtId(rmElmtId);
        this.__lastFile.purgeDependencyOnElmtId(rmElmtId);
    }
    aboutToBeDeleted() {
        this.__statusText.aboutToBeDeleted();
        this.__recording.aboutToBeDeleted();
        this.__recSecs.aboutToBeDeleted();
        this.__lastFile.aboutToBeDeleted();
        SubscriberManager.Get().delete(this.id__());
        this.aboutToBeDeletedInternal();
    }
    private __statusText: ObservedPropertySimplePU<string>;
    get statusText() {
        return this.__statusText.get();
    }
    set statusText(newValue: string) {
        this.__statusText.set(newValue);
    }
    private __recording: ObservedPropertySimplePU<boolean>;
    get recording() {
        return this.__recording.get();
    }
    set recording(newValue: boolean) {
        this.__recording.set(newValue);
    }
    private __recSecs: ObservedPropertySimplePU<number>;
    get recSecs() {
        return this.__recSecs.get();
    }
    set recSecs(newValue: number) {
        this.__recSecs.set(newValue);
    }
    private __lastFile: ObservedPropertySimplePU<string>;
    get lastFile() {
        return this.__lastFile.get();
    }
    set lastFile(newValue: string) {
        this.__lastFile.set(newValue);
    }
    private xcompController: XComponentController;
    private camMgr: camera.CameraManager | null;
    private camInput: camera.CameraInput | null;
    private session: camera.Session | null;
    private previewOut: camera.PreviewOutput | null;
    private videoOut: camera.VideoOutput | null;
    private avRecorder: media.AVRecorder | null;
    private recFd: number;
    private recPath: string;
    private recTimer: number;
    private cameraBooted: boolean;
    private booting: boolean;
    private toggling: boolean;
    private ctx(): common.UIAbilityContext {
        return getContext(this) as common.UIAbilityContext;
    }
    private async requestPermission(): Promise<boolean> {
        try {
            const atMgr = abilityAccessCtrl.createAtManager();
            const res = await atMgr.requestPermissionsFromUser(this.ctx(), ['ohos.permission.CAMERA']);
            return res.authResults.every((r: number) => r === 0);
        }
        catch (err) {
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
            if (d < diff) {
                diff = d;
                best = p;
            }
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
            const caps: camera.CameraOutputCapability = this.camMgr.getSupportedOutputCapability(cams[0], camera.SceneMode.NORMAL_VIDEO);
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
        }
        catch (err) {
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
            const caps: camera.CameraOutputCapability = camMgr.getSupportedOutputCapability(cams[0], camera.SceneMode.NORMAL_VIDEO);
            const vprof = this.pickBest(caps.videoProfiles, 1920, 1080) as camera.VideoProfile;
            if (!vprof) {
                step('FAIL: no video profile supported');
                return;
            }
            step(`R3: profile ${vprof.size.width}x${vprof.size.height}`);
            this.recPath = this.ctx().filesDir +
                `/rec_${Date.now()}.mp4`;
            const file = fs.openSync(this.recPath, fs.OpenMode.READ_WRITE | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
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
        }
        catch (err) {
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
        }
        catch (err) {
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
            if (this.avRecorder) {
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
        }
        catch (e) {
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
        }
        else {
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
            if (this.previewOut) {
                await this.previewOut.release();
                this.previewOut = null;
            }
            if (this.camInput) {
                this.camInput.close();
                this.camInput = null;
            }
            if (this.camMgr) {
                this.camMgr = null;
            }
            this.cameraBooted = false;
        }
        catch (err) {
            console.error('stopCamera failed');
        }
    }
    initialRender() {
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            Stack.create();
            Stack.width('100%');
            Stack.height('100%');
            Stack.backgroundColor('#000000');
        }, Stack);
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            XComponent.create({ id: 'camrec_preview', type: XComponentType.SURFACE, controller: this.xcompController }, "com.runhe.camrec/entry");
            XComponent.width('100%');
            XComponent.height('100%');
            XComponent.onLoad(() => {
                this.boot(this.xcompController.getXComponentSurfaceId());
            });
        }, XComponent);
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            Column.create();
            Column.justifyContent(FlexAlign.End);
            Column.width('100%');
            Column.height('100%');
        }, Column);
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            Blank.create();
        }, Blank);
        Blank.pop();
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            /* 录制时长 + 红点 */
            Row.create({ space: 10 });
            /* 录制时长 + 红点 */
            Row.padding(10);
            /* 录制时长 + 红点 */
            Row.backgroundColor('#66000000');
            /* 录制时长 + 红点 */
            Row.borderRadius(10);
        }, Row);
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            Circle.create({ width: 18, height: 18 });
            Circle.fill(this.recording ? (this.recSecs % 2 === 0 ? '#ff3b30' : '#88202010') : '#555555');
        }, Circle);
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            Text.create(this.recording ? `${this.recSecs}s` : (this.lastFile ? this.statusText : this.statusText));
            Text.fontSize(18);
            Text.fontColor('#ffffff');
        }, Text);
        Text.pop();
        /* 录制时长 + 红点 */
        Row.pop();
        this.observeComponentCreation2((elmtId, isInitialRender) => {
            /* 大按钮 */
            Button.createWithLabel(this.recording ? '停止录像' : '开始录像');
            /* 大按钮 */
            Button.width('80%');
            /* 大按钮 */
            Button.height(96);
            /* 大按钮 */
            Button.fontSize(30);
            /* 大按钮 */
            Button.fontColor('#ffffff');
            /* 大按钮 */
            Button.backgroundColor(this.recording ? '#e05555' : '#22c58b');
            /* 大按钮 */
            Button.margin({ bottom: 40 });
            /* 大按钮 */
            Button.onClick(() => {
                this.toggle();
            });
        }, Button);
        /* 大按钮 */
        Button.pop();
        Column.pop();
        Stack.pop();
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
    rerender() {
        this.updateDirtyElements();
    }
    static getEntryName(): string {
        return "Index";
    }
}
registerNamedRoute(() => new Index(undefined, {}), "", { bundleName: "com.runhe.camrec", moduleName: "entry", pagePath: "pages/Index", pageFullPath: "entry/src/main/ets/pages/Index", integratedHsp: "false", moduleType: "followWithHap" });
