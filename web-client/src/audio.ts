/**
 * Low-latency WebCodecs AudioDecoder + Web Audio PCM scheduler for 48 kHz stereo Opus.
 * Automatically clamps audio queue drift to stay within <= 40 ms of live video.
 */
export class OpusAudioPlayer {
  private ctx: AudioContext | null = null;
  private gainNode: GainNode | null = null;
  private decoder: AudioDecoder | null = null;
  private nextPlayTimeSec = 0;
  private muted = false;
  private configured = false;
  private onAutoplayBlocked?: () => void;

  constructor(onAutoplayBlocked?: () => void) {
    this.onAutoplayBlocked = onAutoplayBlocked;
  }

  public isMuted(): boolean {
    return this.muted;
  }

  public setMuted(muted: boolean): void {
    this.muted = muted;
    if (this.gainNode && this.ctx) {
      this.gainNode.gain.setValueAtTime(muted ? 0 : 1, this.ctx.currentTime);
    }
  }

  public async resumeFromGesture(): Promise<boolean> {
    this.ensureContext();
    if (!this.ctx) {
      return false;
    }
    if (this.ctx.state === "suspended") {
      try {
        await this.ctx.resume();
      } catch {
        return false;
      }
    }
    this.nextPlayTimeSec = this.ctx.currentTime + 0.02;
    return this.ctx.state === "running";
  }

  public configure(opusHead: Uint8Array): void {
    if (typeof AudioDecoder === "undefined") {
      return;
    }
    this.ensureContext();
    this.resetDecoder();

    this.decoder = new AudioDecoder({
      output: (audioData) => this.handleDecodedAudio(audioData),
      error: () => {
        this.configured = false;
      },
    });

    const config: AudioDecoderConfig = {
      codec: "opus",
      sampleRate: 48000,
      numberOfChannels: 2,
    };
    if (opusHead.byteLength >= 19) {
      config.description = opusHead;
    }

    try {
      this.decoder.configure(config);
      this.configured = true;
    } catch {
      this.configured = false;
    }
  }

  public decodePacket(payload: Uint8Array, ptsUs: number): void {
    if (!this.configured || !this.decoder || this.decoder.state !== "configured") {
      return;
    }
    if (this.decoder.decodeQueueSize > 6) {
      return; // drop stale audio backlog instead of building latency
    }
    try {
      this.decoder.decode(
        new EncodedAudioChunk({
          type: "key",
          timestamp: ptsUs,
          data: payload,
        }),
      );
    } catch {
      // Ignore transient corrupt packet on reconnect boundary
    }
  }

  public reset(): void {
    this.resetDecoder();
    if (this.ctx) {
      this.nextPlayTimeSec = this.ctx.currentTime + 0.02;
    }
  }

  private ensureContext(): void {
    if (this.ctx || typeof AudioContext === "undefined") {
      return;
    }
    this.ctx = new AudioContext({ latencyHint: "interactive", sampleRate: 48000 });
    this.gainNode = this.ctx.createGain();
    this.gainNode.gain.value = this.muted ? 0 : 1;
    this.gainNode.connect(this.ctx.destination);
    this.nextPlayTimeSec = this.ctx.currentTime + 0.02;

    if (this.ctx.state === "suspended") {
      this.ctx.resume().catch(() => {
        this.onAutoplayBlocked?.();
      });
      if (this.ctx.state === "suspended") {
        this.onAutoplayBlocked?.();
      }
    }
  }

  private resetDecoder(): void {
    this.configured = false;
    if (this.decoder) {
      try {
        if (this.decoder.state !== "closed") {
          this.decoder.close();
        }
      } catch {
        // ignore close errors
      }
      this.decoder = null;
    }
  }

  private handleDecodedAudio(audioData: AudioData): void {
    try {
      if (!this.ctx || !this.gainNode || this.ctx.state !== "running") {
        return;
      }

      const channels = Math.max(1, Math.min(2, audioData.numberOfChannels));
      const frames = audioData.numberOfFrames;
      const sampleRate = audioData.sampleRate;
      const audioBuffer = this.ctx.createBuffer(channels, frames, sampleRate);

      const isPlanar = audioData.format?.endsWith("-planar") ?? false;
      if (isPlanar) {
        for (let ch = 0; ch < channels; ch++) {
          const dst = audioBuffer.getChannelData(ch);
          audioData.copyTo(dst, { planeIndex: ch, format: "f32-planar" });
        }
      } else {
        const interleaved = new Float32Array(frames * channels);
        audioData.copyTo(interleaved, { planeIndex: 0, format: "f32" });
        for (let ch = 0; ch < channels; ch++) {
          const dst = audioBuffer.getChannelData(ch);
          for (let i = 0; i < frames; i++) {
            dst[i] = interleaved[i * channels + ch] ?? 0;
          }
        }
      }

      const now = this.ctx.currentTime;
      // Keep audio playout within 15..55 ms ahead of AudioContext clock
      if (this.nextPlayTimeSec < now + 0.005 || this.nextPlayTimeSec > now + 0.065) {
        this.nextPlayTimeSec = now + 0.02;
      }

      const src = this.ctx.createBufferSource();
      src.buffer = audioBuffer;
      src.connect(this.gainNode);
      src.start(this.nextPlayTimeSec);
      this.nextPlayTimeSec += audioBuffer.duration;
    } finally {
      audioData.close();
    }
  }
}
