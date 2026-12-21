import assert from "node:assert/strict";
import { test, type TestContext } from "node:test";
import { OpusAudioPlayer, opusConfig } from "../src/audio.js";

const header = new Uint8Array([
  0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64, 1, 1,
  56, 1, 128, 187, 0, 0, 0, 0, 0,
]);

function setGlobal(t: TestContext, name: string, value: unknown): void {
  const original = Object.getOwnPropertyDescriptor(globalThis, name);
  Object.defineProperty(globalThis, name, { configurable: true, value });
  t.after(() => {
    if (original) Object.defineProperty(globalThis, name, original);
    else Reflect.deleteProperty(globalThis, name);
  });
}

function installAudio(t: TestContext) {
  let contextCreations = 0;
  let scheduled = 0;
  let stopped = 0;
  let decoderCloses = 0;
  const gain = {
    value: 1,
    setValueAtTime(value: number) { this.value = value; },
  };
  class FakeContext {
    public state: AudioContextState = "suspended";
    public currentTime = 1;
    public destination = {};
    constructor() { contextCreations++; }
    public createGain() { return { connect() {}, gain }; }
    public addEventListener() {}
    public async resume() { this.state = "running"; }
    public createBuffer(channels: number, frames: number, rate: number) {
      assert.equal(channels, 1);
      assert.equal(rate, 48000);
      return { duration: frames / rate, getChannelData: () => new Float32Array(frames) };
    }
    public createBufferSource() {
      return {
        start() { scheduled++; },
        stop() { stopped++; },
        connect() {},
        disconnect() {},
        onended: null,
        buffer: null,
      };
    }
  }
  class FakeDecoder {
    public state: CodecState = "unconfigured";
    public decodeQueueSize = 0;
    constructor(private readonly callbacks: AudioDecoderInit) {}
    public configure(config: AudioDecoderConfig) {
      assert.equal(config.numberOfChannels, 1);
      this.state = "configured";
    }
    public decode() {
      this.callbacks.output({
        close() {},
        numberOfChannels: 1,
        numberOfFrames: 960,
        sampleRate: 48000,
        copyTo(samples: Float32Array, options: AudioDataCopyToOptions) {
          assert.equal(options.format, "f32-planar");
          samples.fill(0.5);
        },
      } as AudioData);
    }
    public close() {
      this.state = "closed";
      decoderCloses++;
    }
  }
  class FakeChunk {
    constructor(readonly init: EncodedAudioChunkInit) {}
  }
  setGlobal(t, "AudioContext", FakeContext);
  setGlobal(t, "AudioDecoder", FakeDecoder);
  setGlobal(t, "EncodedAudioChunk", FakeChunk);
  return {
    gain,
    scheduled: () => scheduled,
    stopped: () => stopped,
    contexts: () => contextCreations,
    decoderCloses: () => decoderCloses,
  };
}

test("uses channels from a real OpusHead and never passes arbitrary bytes as codec description", () => {
  assert.deepEqual(opusConfig(header), { codec: "opus", sampleRate: 48000, numberOfChannels: 1, description: header });
  assert.deepEqual(opusConfig(new Uint8Array(24)), { codec: "opus", sampleRate: 48000, numberOfChannels: 2 });
});

test("gesture resumes audio at normal gain and same-socket reset stops queued audio", async (t) => {
  const fake = installAudio(t);
  const player = new OpusAudioPlayer();
  player.configure(header);
  assert.equal(player.state(performance.now()), "blocked");
  player.decodePacket(header, 0);
  assert.equal(fake.scheduled(), 0);

  assert.equal(await player.resumeFromGesture(), true);
  assert.equal(player.isMuted(), false);
  assert.equal(fake.gain.value, 1);
  player.decodePacket(header, 20_000);
  assert.equal(player.state(performance.now()), "playing");
  assert.equal(fake.scheduled(), 1);

  player.setMuted(true);
  assert.equal(fake.gain.value, 0);
  player.reset();
  assert.equal(fake.stopped(), 1);
  assert.equal(fake.decoderCloses(), 1);
  assert.equal(player.isMuted(), true);
  player.configure(header);
  assert.equal(fake.contexts(), 1);
  player.setMuted(false);
  player.decodePacket(header, 0);
  assert.equal(fake.scheduled(), 2);
  assert.equal(player.state(performance.now()), "playing");
  player.setDisabled(true);
  assert.equal(fake.stopped(), 2);
  assert.equal(player.state(performance.now()), "disabled");
});
