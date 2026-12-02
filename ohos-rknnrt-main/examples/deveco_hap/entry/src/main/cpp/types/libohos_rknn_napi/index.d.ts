export interface BridgeConfig {
  runtimeDir?: string;
  rknnLib?: string;
  daemonSocket?: string;
}

export interface BridgePingResult {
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

export interface RunResult {
  outputs: Float32Array[];
  elapsedMs: number;
}

export const enum CoreMask {
  AUTO = 0,
  CORE_0 = 1,
  CORE_1 = 2,
  CORE_2 = 4,
  CORE_0_1 = 3,
  CORE_0_1_2 = 7,
  ALL = 0xffff
}

export const configure: (opts: BridgeConfig) => void;
export const ping: () => BridgePingResult;
export const loadModel: (modelPathOrBuffer: string | ArrayBuffer, coreMask?: number) => number;
export const dupContext: (srcHandle: number, coreMask?: number) => number;
export const queryInfo: (handle: number) => ModelInfo;
export const runUint8Async: (handle: number, input: ArrayBuffer | Uint8Array) => Promise<RunResult>;
export const releaseModel: (handle: number) => void;
