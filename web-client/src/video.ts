import {
  CODEC_AV1,
  CODEC_H264,
  CODEC_H265,
  concatBytes,
  extractAvcCodecString,
  sameBytes,
} from "./protocol.js";

interface VideoFormat {
  readonly width: number;
  readonly height: number;
  readonly codec: number;
}

interface VideoPacket {
  readonly bytes: Uint8Array;
  readonly timestamp: number;
  readonly key: boolean;
}

export type VideoIssue = "unavailable" | "unsupported" | "decode-error";

export class ViewerVideo {
  private decoder: VideoDecoder | null = null;
  private format: VideoFormat | null = null;
  private config: Uint8Array | null = null;
  private queuedKey: VideoPacket | null = null;
  private initializing = false;
  private generation = 0;
  private automaticOnly = false;
  private requestedRecovery = false;
  private requestedQueueReset = false;
  private failed = false;
  private awaitingKey = true;

  constructor(
    private readonly onFrame: (frame: VideoFrame) => void,
    private readonly onIssue: (issue: VideoIssue) => void,
    private readonly requestKeyframe: () => void,
  ) {}

  public reset(): void {
    this.releaseDecoder();
    this.format = null;
    this.config = null;
    this.resetRecovery();
  }

  public updateFormat(width: number, height: number, codec: number): boolean {
    if (!width || !height || !codec) return false;
    if (width === this.format?.width && height === this.format.height && codec === this.format.codec) {
      return false;
    }
    if (this.format) {
      this.releaseDecoder();
      this.config = null;
      this.resetRecovery();
    }
    this.format = { width, height, codec };
    return true;
  }

  public configure(bytes: Uint8Array): void {
    if (this.config && sameBytes(this.config, bytes)) return;
    this.releaseDecoder();
    this.config = new Uint8Array(bytes);
    this.resetRecovery();
  }

  public receive(bytes: Uint8Array, timestamp: number, key: boolean): void {
    if (!this.format || this.failed) return;
    const packet = { bytes, timestamp, key };
    if (!this.decoder) {
      if (key) {
        this.queuedKey = packet;
        this.startDecoder();
      }
      return;
    }
    this.submit(packet);
  }

  private resetRecovery(): void {
    this.automaticOnly = false;
    this.requestedRecovery = false;
    this.requestedQueueReset = false;
    this.failed = false;
  }

  private releaseDecoder(): void {
    this.generation++;
    const decoder = this.decoder;
    this.decoder = null;
    this.queuedKey = null;
    this.initializing = false;
    this.awaitingKey = true;
    this.requestedQueueReset = false;
    if (decoder && decoder.state !== "closed") decoder.close();
  }

  private startDecoder(): void {
    if (this.initializing || !this.format) return;
    if (typeof VideoDecoder === "undefined") {
      this.failed = true;
      this.onIssue("unavailable");
      return;
    }
    this.initializing = true;
    void this.configureSupported(this.format, this.generation);
  }

  private async configureSupported(format: VideoFormat, generation: number): Promise<void> {
    const codec = codecString(format.codec, this.config ?? this.queuedKey?.bytes);
    const options: HardwareAcceleration[] = this.automaticOnly
      ? ["no-preference"]
      : ["prefer-hardware", "no-preference"];
    if (codec) {
      for (const hardwareAcceleration of options) {
        const config: VideoDecoderConfig = {
          codec,
          codedWidth: format.width,
          codedHeight: format.height,
          hardwareAcceleration,
          optimizeForLatency: true,
        };
        if (typeof VideoDecoder.isConfigSupported === "function") {
          let supported = false;
          try {
            supported = (await VideoDecoder.isConfigSupported(config)).supported === true;
          } catch {
            // Continue to the next acceleration preference.
          }
          if (generation !== this.generation) return;
          if (!supported) continue;
        }

        let decoder: VideoDecoder;
        try {
          decoder = new VideoDecoder({
            output: (frame) => {
              try {
                if (this.decoder === decoder) this.onFrame(frame);
              } finally {
                frame.close();
              }
            },
            error: () => this.recover(decoder),
          });
        } catch {
          continue;
        }
        try {
          decoder.configure(config);
        } catch {
          if (decoder.state !== "closed") decoder.close();
          continue;
        }

        this.decoder = decoder;
        this.initializing = false;
        const key = this.queuedKey;
        this.queuedKey = null;
        if (key) this.submit(key);
        return;
      }
    }
    this.initializing = false;
    this.failed = true;
    this.queuedKey = null;
    this.onIssue("unsupported");
  }

  private submit(packet: VideoPacket): void {
    const decoder = this.decoder;
    if (!decoder || decoder.state !== "configured") return;
    if (!packet.key) {
      if (this.awaitingKey) return;
      if (decoder.decodeQueueSize > 8) {
        // Avoid feeding broken inter-frame references after dropping a delta frame:
        // gate remaining deltas until the next keyframe arrives.
        this.awaitingKey = true;
        if (!this.requestedQueueReset) {
          this.requestedQueueReset = true;
          this.requestKeyframe();
        }
        return;
      }
    }

    const data = packet.key && this.config ? concatBytes(this.config, packet.bytes) : packet.bytes;
    try {
      decoder.decode(new EncodedVideoChunk({
        type: packet.key ? "key" : "delta",
        timestamp: packet.timestamp,
        data,
      }));
      if (packet.key) {
        this.awaitingKey = false;
        this.requestedQueueReset = false;
      }
    } catch {
      this.recover(decoder);
    }
  }

  private recover(decoder: VideoDecoder): void {
    if (decoder !== this.decoder) return;
    this.releaseDecoder();
    this.automaticOnly = true;
    if (!this.requestedRecovery) {
      this.requestedRecovery = true;
      this.requestKeyframe();
      return;
    }
    this.failed = true;
    this.onIssue("decode-error");
  }
}

function codecString(codec: number, config: Uint8Array | undefined): string | null {
  if (codec === CODEC_H264) return config ? extractAvcCodecString(config) : "avc1.64002a";
  if (codec === CODEC_H265) return "hev1.1.6.L120.90";
  if (codec === CODEC_AV1) return "av01.0.08M.08";
  return null;
}
