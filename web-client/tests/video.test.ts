import assert from "node:assert/strict";
import { test, type TestContext } from "node:test";
import { CODEC_H264 } from "../src/protocol.js";
import { ViewerVideo, type VideoIssue } from "../src/video.js";

const codecConfig = new Uint8Array([0, 0, 0, 1, 0x67, 0x42, 0xc0, 0x2a, 0x10]);
const packet = new Uint8Array([0, 0, 0, 1, 0x65, 1, 2, 3]);
const ready = (): Promise<void> => new Promise((resolve) => setImmediate(resolve));

function installDecoder(
  t: TestContext,
  supports: (config: VideoDecoderConfig) => boolean | Promise<boolean>,
) {
  const probes: VideoDecoderConfig[] = [];
  const decoders: TestDecoder[] = [];
  class TestDecoder {
    public static async isConfigSupported(config: VideoDecoderConfig): Promise<VideoDecoderSupport> {
      probes.push(config);
      return { config, supported: await supports(config) };
    }

    public state: CodecState = "unconfigured";
    public decodeQueueSize = 0;
    public count = 0;
    public closedFrames = 0;
    public config: VideoDecoderConfig | null = null;

    constructor(private readonly callbacks: VideoDecoderInit) {
      decoders.push(this);
    }

    public configure(config: VideoDecoderConfig): void {
      this.config = config;
      this.state = "configured";
    }

    public close(): void {
      this.state = "closed";
    }

    public decode(): void {
      this.count++;
      this.callbacks.output({ close: () => { this.closedFrames++; } } as VideoFrame);
    }

    public emitError(): void {
      this.state = "closed";
      this.callbacks.error(new DOMException("Synthetic failure", "EncodingError"));
    }
  }
  class TestChunk {
    constructor(readonly init: EncodedVideoChunkInit) {}
  }
  for (const [name, value] of [["VideoDecoder", TestDecoder], ["EncodedVideoChunk", TestChunk]] as const) {
    const original = Object.getOwnPropertyDescriptor(globalThis, name);
    Object.defineProperty(globalThis, name, { configurable: true, value });
    t.after(() => {
      if (original) Object.defineProperty(globalThis, name, original);
      else Reflect.deleteProperty(globalThis, name);
    });
  }
  return { probes, decoders };
}

function createPlayer() {
  let drawn = 0;
  let recoveryCount = 0;
  const issues: VideoIssue[] = [];
  const video = new ViewerVideo(() => { drawn++; }, (issue) => issues.push(issue), () => { recoveryCount++; });
  video.updateFormat(320, 180, CODEC_H264);
  video.configure(codecConfig);
  return { video, issues, drawn: () => drawn, recoveries: () => recoveryCount };
}

test("probes the exact AVC format and falls back automatically when hardware is unsupported", async (t) => {
  const { probes, decoders } = installDecoder(t, (config) => config.hardwareAcceleration === "no-preference");
  const { video, drawn, recoveries } = createPlayer();
  video.receive(packet, 0, true);
  await ready();

  assert.deepEqual(probes.map((config) => config.hardwareAcceleration), ["prefer-hardware", "no-preference"]);
  assert.ok(probes.every((config) => config.codec === "avc1.42c02a" && config.codedWidth === 320));
  assert.equal(decoders[0]?.closedFrames, 1);
  assert.equal(drawn(), 1);
  assert.equal(recoveries(), 0);
});

test("duplicate format or configuration metadata keeps a working decoder", async (t) => {
  const { decoders } = installDecoder(t, () => true);
  const { video, drawn } = createPlayer();
  video.receive(packet, 0, true);
  await ready();
  assert.equal(video.updateFormat(320, 180, CODEC_H264), false);
  video.configure(new Uint8Array(codecConfig));
  video.receive(packet, 33000, false);
  assert.equal(decoders.length, 1);
  assert.equal(drawn(), 2);
});

test("reports an unsupported format without retrying every frame or requesting a bridge reset", async (t) => {
  const { probes, decoders } = installDecoder(t, () => false);
  const { video, issues, recoveries } = createPlayer();
  video.receive(packet, 0, true);
  await ready();
  video.receive(packet, 1000, true);
  await ready();
  assert.equal(probes.length, 2);
  assert.equal(decoders.length, 0);
  assert.deepEqual(issues, ["unsupported"]);
  assert.equal(recoveries(), 0);
});

test("a live decoder failure requests one fresh keyframe and uses automatic selection to recover", async (t) => {
  const { decoders } = installDecoder(t, () => true);
  const { video, issues, recoveries } = createPlayer();
  video.receive(packet, 0, true);
  await ready();
  decoders[0]?.emitError();
  video.receive(packet, 33000, true);
  await ready();
  assert.equal(decoders[1]?.config?.hardwareAcceleration, "no-preference");
  decoders[1]?.emitError();
  video.receive(packet, 66000, true);
  await ready();
  assert.equal(recoveries(), 1);
  assert.equal(decoders.length, 2);
  assert.deepEqual(issues, ["decode-error"]);
});

test("an in-flight support probe cannot configure the decoder for a replaced stream", async (t) => {
  let resolveSupport: (supported: boolean) => void = () => {};
  const { decoders } = installDecoder(t, () => new Promise((resolve) => { resolveSupport = resolve; }));
  const { video, drawn } = createPlayer();
  video.receive(packet, 0, true);
  video.reset();
  resolveSupport(true);
  await ready();
  assert.equal(decoders.length, 0);
  assert.equal(drawn(), 0);
});

test("overload delta drop gates broken references until a fresh keyframe arrives", async (t) => {
  const { decoders } = installDecoder(t, () => true);
  const { video, drawn, recoveries } = createPlayer();
  video.receive(packet, 0, true);
  await ready();
  assert.equal(drawn(), 1);

  const dec = decoders[0]!;
  // Moderate gaming burst (queue <= 8) must keep decoding without dropping deltas.
  dec.decodeQueueSize = 5;
  video.receive(packet, 16_000, false);
  assert.equal(drawn(), 2);
  assert.equal(recoveries(), 0);

  // Severe backlog (> 8) gates remaining deltas until the next keyframe rather than corrupting the GOP.
  dec.decodeQueueSize = 9;
  video.receive(packet, 32_000, false);
  dec.decodeQueueSize = 0;
  video.receive(packet, 48_000, false);
  assert.equal(drawn(), 2);
  assert.equal(recoveries(), 1);

  // Resumes cleanly on the next keyframe and subsequent deltas.
  video.receive(packet, 64_000, true);
  video.receive(packet, 80_000, false);
  assert.equal(drawn(), 4);
});
