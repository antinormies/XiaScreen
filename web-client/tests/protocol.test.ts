import assert from "node:assert/strict";
import { describe, it } from "node:test";
import {
  CODEC_H264,
  CODEC_OPUS,
  WS_FLAG_CLIENT_RESIZED,
  WS_FLAG_CONFIG,
  WS_FLAG_KEYFRAME,
  WS_MEDIA_HEADER_BYTES,
  WS_TYPE_GEOMETRY,
  WS_TYPE_VIDEO,
  extractAvcCodecString,
  parseGeometryPayload,
  parseMediaEnvelope,
} from "../src/protocol.js";

describe("web-client binary protocol parser", () => {
  it("parses 20-byte media envelope and payload cleanly", () => {
    const buf = new ArrayBuffer(WS_MEDIA_HEADER_BYTES + 4);
    const view = new DataView(buf);
    view.setUint8(0, WS_TYPE_VIDEO);
    view.setUint8(1, WS_FLAG_KEYFRAME);
    view.setBigUint64(4, 16667n, false);
    view.setBigUint64(12, 1700000000123n, false);
    const bytes = new Uint8Array(buf, WS_MEDIA_HEADER_BYTES);
    bytes.set([0x00, 0x00, 0x00, 0x01]);

    const parsed = parseMediaEnvelope(buf);
    assert.ok(parsed);
    assert.equal(parsed.type, WS_TYPE_VIDEO);
    assert.equal(parsed.isConfig, false);
    assert.equal(parsed.isKeyframe, true);
    assert.equal(parsed.ptsUs, 16667);
    assert.equal(parsed.captureWallUs, 1700000000123);
    assert.deepEqual(Array.from(parsed.payload), [0, 0, 0, 1]);
  });

  it("parses session geometry payload", () => {
    const buf = new ArrayBuffer(WS_MEDIA_HEADER_BYTES + 16);
    const view = new DataView(buf);
    view.setUint8(0, WS_TYPE_GEOMETRY);
    view.setUint8(1, WS_FLAG_CLIENT_RESIZED | WS_FLAG_CONFIG);
    view.setUint32(WS_MEDIA_HEADER_BYTES + 0, 1920, false);
    view.setUint32(WS_MEDIA_HEADER_BYTES + 4, 1080, false);
    view.setUint32(WS_MEDIA_HEADER_BYTES + 8, CODEC_H264, false);
    view.setUint32(WS_MEDIA_HEADER_BYTES + 12, CODEC_OPUS, false);

    const env = parseMediaEnvelope(buf);
    assert.ok(env);
    const geo = parseGeometryPayload(env.payload, env.flags);
    assert.ok(geo);
    assert.equal(geo.width, 1920);
    assert.equal(geo.height, 1080);
    assert.equal(geo.videoCodec, CODEC_H264);
    assert.equal(geo.audioCodec, CODEC_OPUS);
    assert.equal(geo.clientResized, true);
  });

  it("extracts exact avc1 profile/level string from Annex-B SPS", () => {
    const sps = new Uint8Array([0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x2a, 0xac]);
    assert.equal(extractAvcCodecString(sps), "avc1.64002a");
  });
});
