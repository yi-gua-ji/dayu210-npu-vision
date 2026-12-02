import rknn, { CoreMask } from 'libohos_rknn_napi.so';
import { common } from '@kit.AbilityKit';

@Entry
@Component
struct Index {
  @State statusText: string = 'Ready';
  @State resultText: string = '';
  @State useDaemon: boolean = true;
  @State daemonSocket: string = '/data/local/tmp/rknn_bridge.sock';

  private ctxHandles: number[] = [];

  private async runThreeCoreDemo(): Promise<void> {
    this.statusText = 'Initializing RKNN Bridge...';
    this.resultText = '';

    try {
      if (this.useDaemon) {
        rknn.configure({ daemonSocket: this.daemonSocket });
      } else {
        const ctx = getContext(this) as common.UIAbilityContext;
        rknn.configure({ runtimeDir: `${ctx.filesDir}/rknn_runtime`, daemonSocket: '' });
      }

      const ping = rknn.ping();
      if (!ping.ok) {
        this.statusText = 'Bridge ping failed. Check rknn_runtime or daemon socket.';
        return;
      }

      // Load .rknn directly from rawfile ArrayBuffer (never writes decrypted model to disk)
      const resMgr = (getContext(this) as common.UIAbilityContext).resourceManager;
      const modelBytes: Uint8Array = await resMgr.getRawFileContent('mobilenet_v1.rknn');
      const imgBytes: Uint8Array = await resMgr.getRawFileContent('dog_224x224.rgb');

      // Weight-shared 3-core NPU pool (RK3588 CORE_0 / CORE_1 / CORE_2)
      const h0 = rknn.loadModel(modelBytes.buffer as ArrayBuffer, CoreMask.CORE_0);
      const h1 = rknn.dupContext(h0, CoreMask.CORE_1);
      const h2 = rknn.dupContext(h0, CoreMask.CORE_2);
      this.ctxHandles = [h0, h1, h2];

      const info = rknn.queryInfo(h0);
      this.statusText = `NPU Ready | API ${info.apiVersion} | DRV ${info.drvVersion}`;

      // Dispatch 3 concurrent async NPU inferences on 3 NPU cores without blocking ArkTS UI thread
      const t0 = Date.now();
      const [r0, r1, r2] = await Promise.all([
        rknn.runUint8Async(h0, imgBytes),
        rknn.runUint8Async(h1, imgBytes),
        rknn.runUint8Async(h2, imgBytes)
      ]);
      const wallMs = Date.now() - t0;

      const top1 = this.argmax(r0.outputs[0]);
      this.resultText =
        `Mode: ${ping.isDaemon ? 'Daemon' : 'Embedded'} (worker PID ${ping.workerPid})\n` +
        `3-Core Parallel Wall: ${wallMs} ms\n` +
        `Per-core: [${r0.elapsedMs.toFixed(2)}, ${r1.elapsedMs.toFixed(2)}, ${r2.elapsedMs.toFixed(2)}] ms\n` +
        `Top-1 Class: #${top1.index} (score=${top1.score.toFixed(4)})`;
    } catch (err) {
      this.statusText = `Error: ${JSON.stringify(err)}`;
    } finally {
      for (const h of this.ctxHandles) {
        rknn.releaseModel(h);
      }
      this.ctxHandles = [];
    }
  }

  private argmax(arr: Float32Array): { index: number; score: number } {
    let bestIdx = 0;
    let bestVal = arr[0];
    for (let i = 1; i < arr.length; i++) {
      if (arr[i] > bestVal) {
        bestVal = arr[i];
        bestIdx = i;
      }
    }
    return { index: bestIdx, score: bestVal };
  }

  build() {
    Column({ space: 16 }) {
      Text('ohos-rknnrt ArkTS 3-Core NPU Demo')
        .fontSize(22)
        .fontWeight(FontWeight.Bold)

      Row({ space: 12 }) {
        Toggle({ type: ToggleType.Switch, isOn: this.useDaemon })
          .onChange((v: boolean) => { this.useDaemon = v; })
        Text(this.useDaemon ? 'Daemon Socket Mode (HAP Sandbox)' : 'Embedded Auto-Spawn Mode')
          .fontSize(14)
      }

      Button('Run 3-Core Parallel NPU Inference')
        .onClick(() => { this.runThreeCoreDemo(); })

      Text(this.statusText).fontSize(14).fontColor('#333333')
      Text(this.resultText).fontSize(14).fontColor('#0055aa')
    }
    .padding(24)
    .width('100%')
  }
}
