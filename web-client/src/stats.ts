export interface StreamReading {
  readonly resolution: { readonly width: number; readonly height: number } | null;
  readonly displayedFps: number | null;
  readonly incomingMbps: number | null;
}

export class StreamStats {
  private resolution: StreamReading["resolution"] = null;
  private receivedVideo = false;
  private frames = 0;
  private videoBytes = 0;

  constructor(private lastSampleMs: number) {}

  public reset(nowMs: number): void {
    this.resolution = null;
    this.receivedVideo = false;
    this.frames = 0;
    this.videoBytes = 0;
    this.lastSampleMs = nowMs;
  }

  public recordDraw(width: number, height: number): void {
    if (!this.resolution || this.resolution.width !== width || this.resolution.height !== height) {
      this.resolution = { width, height };
    }
    this.frames++;
  }

  public recordVideoBytes(bytes: number): void {
    this.receivedVideo = true;
    this.videoBytes += bytes;
  }

  public sample(nowMs: number): StreamReading {
    const elapsedMs = nowMs - this.lastSampleMs;
    const validInterval = elapsedMs > 0 && elapsedMs <= 4000;
    const reading = {
      resolution: this.resolution,
      displayedFps: validInterval && this.resolution ? (this.frames * 1000) / elapsedMs : null,
      incomingMbps: validInterval && this.receivedVideo ? (this.videoBytes * 8) / (elapsedMs * 1000) : null,
    };
    this.lastSampleMs = nowMs;
    this.frames = 0;
    this.videoBytes = 0;
    return reading;
  }
}

export type BridgeState = "idle" | "connecting" | "streaming" | "reconnecting";

export function isBridgeState(value: unknown): value is BridgeState {
  return value === "idle" || value === "connecting" || value === "streaming" || value === "reconnecting";
}

export function startsStreamEpoch(
  previous: BridgeState | null,
  next: BridgeState,
  sourceChanged: boolean,
): boolean {
  if (sourceChanged || next === "idle" || next === "reconnecting") return true;
  return next === "connecting" && previous === "streaming";
}
