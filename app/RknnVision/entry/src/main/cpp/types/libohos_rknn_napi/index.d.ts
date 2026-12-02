export interface BridgeConfig {
  runtimeDir?: string;
  rknnLib?: string;
  daemonSocket?: string;
}

export interface BridgePing {
  ok: boolean;
  workerPid: number;
  isDaemon: boolean;
  activeContexts: number;
  activeChannels: number;
  rknnLib: string;
}

export interface ModelInfo {
  apiVersion: string;
  drvVersion: string;
  nInput: number;
  nOutput: number;
}

export interface VisionResult {
  jpeg: ArrayBuffer;
  text: string;
  elapsedMs: number;
}

export const configure: (cfg: BridgeConfig) => void;
export const ping: () => BridgePing;
export const loadModel: (model: ArrayBuffer | string, coreMask?: number) => number;
export const queryInfo: (handle: number) => ModelInfo;
export const setSynset: (labels: ArrayBuffer) => number;
export const runVisionAsync: (handle: number, mode: number, jpeg: ArrayBuffer, handle2?: number) => Promise<VisionResult>;

export interface FrameResult {
  rects: number[];   // normalized x,y,x2,y2 per instance
  points: number[];  // normalized x,y per keypoint
  text: string;
  elapsedMs: number;
}

export const runFrameAsync: (handle: number, mode: number, nv21: ArrayBuffer, w: number, h: number, handle2?: number) => Promise<FrameResult>;
export const releaseModel: (handle: number) => void;
