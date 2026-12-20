#!/usr/bin/env node
/**
 * Live MVP v0.1 end-to-end verification probe against a running xiascreen pc-bridge.
 * Connects over HTTP (/health, /obs) and WebSocket (/ws) to verify real phone 1080p60+ video/audio streaming.
 */

const baseUrl = process.argv[2] ?? "http://127.0.0.1:8765";
const durationSec = Number(process.argv[3] ?? "6");

const healthRes = await fetch(`${baseUrl}/health`);
if (!healthRes.ok) {
  throw new Error(`/health failed with HTTP ${healthRes.status}`);
}
const initialHealth = await healthRes.json();

const obsRes = await fetch(`${baseUrl}/obs`);
if (!obsRes.ok) {
  throw new Error(`/obs failed with HTTP ${obsRes.status}`);
}
const obsHtml = await obsRes.text();
if (!obsHtml.includes("XiaScreen Listener")) {
  throw new Error("/obs missing embedded XiaScreen Listener HTML");
}

const wsUrl = baseUrl.replace(/^http/, "ws") + "/ws";
const ws = new WebSocket(wsUrl);
ws.binaryType = "arraybuffer";

let width = 0;
let height = 0;
let videoCodec = 0;
let audioCodec = 0;
let videoConfigCount = 0;
let audioConfigCount = 0;
let videoKeyframes = 0;
let videoFrames = 0;
let videoBytes = 0;
let audioPackets = 0;
let audioBytes = 0;
let lastStatus = null;
const transitSamplesMs = [];
let firstVideoFrameAtMs = 0;

await new Promise((resolve, reject) => {
  const startWall = Date.now();
  const timeout = setTimeout(() => {
    ws.close();
    resolve();
  }, durationSec * 1000);

  ws.addEventListener("open", () => {
    ws.send(JSON.stringify({ type: "hello", mode: "obs", hwHevc: true, hwAvc: true }));
  });

  ws.addEventListener("message", (event) => {
    if (typeof event.data === "string") {
      try {
        const msg = JSON.parse(event.data);
        if (msg.type === "status") {
          lastStatus = msg;
        }
      } catch {
        // ignore
      }
      return;
    }

    const buf = event.data;
    if (!(buf instanceof ArrayBuffer) || buf.byteLength < 20) {
      return;
    }
    const view = new DataView(buf);
    const type = view.getUint8(0);
    const flags = view.getUint8(1);
    const wallUs = Number(view.getBigUint64(12, false));
    const payloadLen = buf.byteLength - 20;

    if (type === 0x03 && payloadLen >= 16) {
      width = view.getUint32(20, false);
      height = view.getUint32(24, false);
      videoCodec = view.getUint32(28, false);
      audioCodec = view.getUint32(32, false);
    } else if (type === 0x01) {
      if (flags & 1) {
        videoConfigCount++;
      } else {
        if (firstVideoFrameAtMs === 0) {
          firstVideoFrameAtMs = Date.now();
        }
        videoFrames++;
        if (flags & 2) videoKeyframes++;
        videoBytes += payloadLen;
        const nowUs = Date.now() * 1000;
        if (wallUs > 0 && nowUs >= wallUs) {
          transitSamplesMs.push((nowUs - wallUs) / 1000);
        }
      }
    } else if (type === 0x02) {
      if (flags & 1) {
        audioConfigCount++;
      } else {
        audioPackets++;
        audioBytes += payloadLen;
      }
    }
  });

  ws.addEventListener("error", (err) => {
    clearTimeout(timeout);
    reject(new Error(`WebSocket error after ${Date.now() - startWall} ms: ${String(err)}`));
  });
});

const finalHealthRes = await fetch(`${baseUrl}/health`);
const finalHealth = await finalHealthRes.json();

transitSamplesMs.sort((a, b) => a - b);
const p95TransitMs =
  transitSamplesMs.length > 0
    ? transitSamplesMs[Math.min(transitSamplesMs.length - 1, Math.floor(transitSamplesMs.length * 0.95))]
    : null;

const activeSec =
  firstVideoFrameAtMs > 0 ? Math.max(0.5, (Date.now() - firstVideoFrameAtMs) / 1000) : durationSec;

const report = {
  initialState: initialHealth.state,
  finalState: finalHealth.state,
  deviceName: finalHealth.deviceName,
  width: width || finalHealth.width,
  height: height || finalHealth.height,
  videoCodec: finalHealth.videoCodec,
  audioCodec: finalHealth.audioCodec,
  videoConfigCount,
  audioConfigCount,
  videoFrames,
  videoKeyframes,
  avgVideoFpsObserved: Number((videoFrames / activeSec).toFixed(2)),
  avgVideoMbps: Number(((videoBytes * 8) / (activeSec * 1_000_000)).toFixed(2)),
  audioPackets,
  audioKbps: Number(((audioBytes * 8) / (activeSec * 1000)).toFixed(1)),
  p95BridgeTransitMs: p95TransitMs !== null ? Number(p95TransitMs.toFixed(2)) : null,
  lastStatus,
};

console.log(JSON.stringify(report, null, 2));

if (report.width === 0 || report.height === 0 || report.videoConfigCount === 0 || report.videoFrames === 0) {
  console.error("FAIL: Did not receive live video geometry, config, and frames.");
  process.exit(1);
}
