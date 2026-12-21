import { sameBytes } from "./protocol.js";

export type PlaybackState =
  "waiting" | "disabled" | "blocked" | "muted" | "playing" | "quiet" | "unavailable";

const OPUS_HEAD = [0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64];
const SAMPLE_RATE = 48000;

export function opusConfig(bytes: Uint8Array): AudioDecoderConfig {
  const channels = bytes[9];
  const hasHeader = bytes.length >= 19 &&
    OPUS_HEAD.every((byte, index) => bytes[index] === byte) &&
    (channels === 1 || channels === 2);
  return {
    codec: "opus",
    sampleRate: SAMPLE_RATE,
    numberOfChannels: hasHeader ? channels : 2,
    ...(hasHeader ? { description: bytes } : {}),
  };
}

/** Schedules scrcpy's decoded Opus on the local Web Audio output. */
export class OpusAudioPlayer {
  private ctx: AudioContext | null = null;
  private gainNode: GainNode | null = null;
  private decoder: AudioDecoder | null = null;
  private configuredBytes: Uint8Array | null = null;
  private readonly scheduled = new Set<AudioBufferSourceNode>();
  private nextPlayTimeSec = 0;
  private lastOutputMs = Number.NEGATIVE_INFINITY;
  private lastSignalMs = Number.NEGATIVE_INFINITY;
  private muted = false;
  private disabled = false;
  private unavailable = false;

  constructor(private readonly onStateChanged: () => void = () => {}) {}

  public state(nowMs: number): PlaybackState {
    if (this.disabled) return "disabled";
    if (this.unavailable) return "unavailable";
    if (this.muted) return "muted";
    if (this.ctx && this.ctx.state !== "running") return "blocked";
    if (nowMs - this.lastOutputMs > 1800) return "waiting";
    return nowMs - this.lastSignalMs <= 700 ? "playing" : "quiet";
  }

  public isMuted(): boolean {
    return this.muted;
  }

  public setMuted(muted: boolean): void {
    this.muted = muted;
    if (this.gainNode && this.ctx) {
      this.gainNode.gain.setValueAtTime(muted ? 0 : 1, this.ctx.currentTime);
    }
    this.onStateChanged();
  }

  public setDisabled(disabled: boolean): void {
    if (disabled === this.disabled) return;
    this.disabled = disabled;
    if (disabled) this.clearStream();
    this.onStateChanged();
  }

  public async resumeFromGesture(): Promise<boolean> {
    if (this.disabled || this.unavailable) return false;
    this.ensureContext();
    const ctx = this.ctx;
    if (!ctx) return false;
    if (ctx.state !== "running") {
      try {
        await ctx.resume();
      } catch {
        this.onStateChanged();
        return false;
      }
    }
    this.onStateChanged();
    return ctx.state === "running";
  }

  public configure(bytes: Uint8Array): void {
    if (this.configuredBytes && sameBytes(this.configuredBytes, bytes)) return;
    this.clearStream();
    this.disabled = false;
    this.configuredBytes = new Uint8Array(bytes);
    this.ensureContext();
    if (!this.ctx || typeof AudioDecoder === "undefined") {
      this.unavailable = true;
    } else {
      let decoder: AudioDecoder;
      try {
        decoder = new AudioDecoder({
          output: (data) => this.handleDecodedAudio(decoder, data),
          error: () => {
            if (this.decoder === decoder) this.fail();
          },
        });
        this.decoder = decoder;
        decoder.configure(opusConfig(this.configuredBytes));
      } catch {
        this.fail();
      }
    }
    this.onStateChanged();
  }

  public decodePacket(payload: Uint8Array, ptsUs: number): void {
    if (this.disabled || this.unavailable || !this.decoder ||
        this.decoder.state !== "configured" || this.decoder.decodeQueueSize > 6) return;
    try {
      this.decoder.decode(new EncodedAudioChunk({ type: "key", timestamp: ptsUs, data: payload }));
    } catch {
      this.fail();
    }
  }

  public reset(): void {
    this.clearStream();
    this.disabled = false;
    this.onStateChanged();
  }

  private clearStream(): void {
    this.configuredBytes = null;
    this.unavailable = false;
    this.lastOutputMs = Number.NEGATIVE_INFINITY;
    this.lastSignalMs = Number.NEGATIVE_INFINITY;
    this.clearScheduledAudio();
    const decoder = this.decoder;
    this.decoder = null;
    if (decoder && decoder.state !== "closed") decoder.close();
  }

  private clearScheduledAudio(): void {
    for (const source of this.scheduled) {
      source.stop();
      source.disconnect();
      source.onended = null;
    }
    this.scheduled.clear();
    this.nextPlayTimeSec = 0;
  }

  private fail(): void {
    this.clearScheduledAudio();
    this.unavailable = true;
    this.onStateChanged();
  }

  private ensureContext(): void {
    if (this.ctx || typeof AudioContext === "undefined") return;
    try {
      const ctx = new AudioContext({ latencyHint: "interactive", sampleRate: SAMPLE_RATE });
      const gain = ctx.createGain();
      gain.gain.value = this.muted ? 0 : 1;
      gain.connect(ctx.destination);
      ctx.addEventListener("statechange", () => {
        if (ctx.state !== "running") this.clearScheduledAudio();
        this.onStateChanged();
      });
      this.ctx = ctx;
      this.gainNode = gain;
    } catch {
      this.unavailable = true;
    }
  }

  private handleDecodedAudio(decoder: AudioDecoder, data: AudioData): void {
    try {
      const ctx = this.ctx;
      const gain = this.gainNode;
      if (decoder !== this.decoder || this.unavailable || ctx?.state !== "running" || !gain) return;

      const time = ctx.currentTime;
      if (this.nextPlayTimeSec < time + 0.005) this.nextPlayTimeSec = time + 0.02;
      if (this.nextPlayTimeSec > time + 0.065) return;

      const channels = Math.min(data.numberOfChannels, 2);
      const buffer = ctx.createBuffer(channels, data.numberOfFrames, data.sampleRate);
      let signal = false;
      for (let ch = 0; ch < channels; ch++) {
        const samples = buffer.getChannelData(ch);
        data.copyTo(samples, { planeIndex: ch, format: "f32-planar" });
        if (!signal) {
          for (let index = 0; index < samples.length; index += 8) {
            if (Math.abs(samples[index] ?? 0) > 0.002) {
              signal = true;
              break;
            }
          }
        }
      }

      const source = ctx.createBufferSource();
      source.buffer = buffer;
      source.connect(gain);
      source.onended = () => {
        this.scheduled.delete(source);
        source.disconnect();
      };
      source.start(this.nextPlayTimeSec);
      this.scheduled.add(source);
      this.nextPlayTimeSec += buffer.duration;
      this.lastOutputMs = performance.now();
      if (signal) this.lastSignalMs = this.lastOutputMs;
    } catch {
      this.fail();
    } finally {
      data.close();
    }
  }
}
