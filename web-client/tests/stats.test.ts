import assert from "node:assert/strict";
import { test } from "node:test";
import { StreamStats, startsStreamEpoch } from "../src/stats.js";

test("reports measured canvas draws and incoming video payload bits over monotonic time", () => {
  const stats = new StreamStats(1000);
  assert.deepEqual(stats.sample(2000), { resolution: null, displayedFps: null, incomingMbps: null });

  for (let frame = 0; frame < 30; frame++) stats.recordDraw(1920, 1080);
  stats.recordVideoBytes(750_000);
  assert.deepEqual(stats.sample(3500), {
    resolution: { width: 1920, height: 1080 },
    displayedFps: 20,
    incomingMbps: 4,
  });
  assert.deepEqual(stats.sample(4500), {
    resolution: { width: 1920, height: 1080 },
    displayedFps: 0,
    incomingMbps: 0,
  });
});

test("reports bitrate independently of drawing and clears measurements on reconnect", () => {
  const stats = new StreamStats(1000);
  stats.recordVideoBytes(125_000);
  assert.deepEqual(stats.sample(2000), { resolution: null, displayedFps: null, incomingMbps: 1 });
  stats.recordDraw(320, 180);
  stats.recordVideoBytes(90_000);
  stats.reset(2500);
  assert.deepEqual(stats.sample(3500), { resolution: null, displayedFps: null, incomingMbps: null });
});

test("does not publish a stale rate from a long timer suspension", () => {
  const stats = new StreamStats(1000);
  stats.recordDraw(320, 180);
  stats.recordVideoBytes(90_000);
  assert.deepEqual(stats.sample(8000), {
    resolution: { width: 320, height: 180 }, displayedFps: null, incomingMbps: null,
  });
});

test("detects a new stream on loss or source change but preserves ordinary startup metadata", () => {
  assert.equal(startsStreamEpoch("streaming", "reconnecting", false), true);
  assert.equal(startsStreamEpoch("streaming", "connecting", false), true);
  assert.equal(startsStreamEpoch("streaming", "streaming", true), true);
  assert.equal(startsStreamEpoch("connecting", "idle", false), true);
  assert.equal(startsStreamEpoch("connecting", "connecting", false), false);
  assert.equal(startsStreamEpoch("connecting", "streaming", false), false);
});
