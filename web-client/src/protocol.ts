export const WS_MEDIA_HEADER_BYTES = 20;

export const WS_TYPE_VIDEO = 0x01;
export const WS_TYPE_AUDIO = 0x02;
export const WS_TYPE_GEOMETRY = 0x03;

export const WS_FLAG_CONFIG = 1 << 0;
export const WS_FLAG_KEYFRAME = 1 << 1;
export const WS_FLAG_CLIENT_RESIZED = 1 << 2;

export const CODEC_H264 = 0x68323634;
export const CODEC_H265 = 0x68323635;
export const CODEC_AV1 = 0x00617631;
export const CODEC_OPUS = 0x6f707573;

export interface ParsedMediaEnvelope {
  readonly type: number;
  readonly flags: number;
  readonly isConfig: boolean;
  readonly isKeyframe: boolean;
  readonly ptsUs: number;
  readonly captureWallUs: number;
  readonly payload: Uint8Array;
}

export interface ParsedGeometry {
  readonly width: number;
  readonly height: number;
  readonly videoCodec: number;
  readonly audioCodec: number;
  readonly clientResized: boolean;
}

export function parseMediaEnvelope(buffer: ArrayBuffer): ParsedMediaEnvelope | null {
  if (buffer.byteLength < WS_MEDIA_HEADER_BYTES) {
    return null;
  }
  const view = new DataView(buffer);
  const type = view.getUint8(0);
  const flags = view.getUint8(1);
  const ptsBig = view.getBigUint64(4, false);
  const wallBig = view.getBigUint64(12, false);

  return {
    type,
    flags,
    isConfig: (flags & WS_FLAG_CONFIG) !== 0,
    isKeyframe: (flags & WS_FLAG_KEYFRAME) !== 0,
    ptsUs: Number(ptsBig),
    captureWallUs: Number(wallBig),
    payload: new Uint8Array(buffer, WS_MEDIA_HEADER_BYTES),
  };
}

export function parseGeometryPayload(payload: Uint8Array, flags: number): ParsedGeometry | null {
  if (payload.byteLength < 16) {
    return null;
  }
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    width: view.getUint32(0, false),
    height: view.getUint32(4, false),
    videoCodec: view.getUint32(8, false),
    audioCodec: view.getUint32(12, false),
    clientResized: (flags & WS_FLAG_CLIENT_RESIZED) !== 0,
  };
}

/**
 * Extracts an exact WebCodecs H.264 codec string (e.g. "avc1.64002a") from an Annex-B SPS NAL.
 */
export function extractAvcCodecString(annexB: Uint8Array): string {
  for (let i = 0; i + 7 < annexB.length; i++) {
    let startLen = 0;
    if (annexB[i] === 0 && annexB[i + 1] === 0 && annexB[i + 2] === 1) {
      startLen = 3;
    } else if (
      annexB[i] === 0 &&
      annexB[i + 1] === 0 &&
      annexB[i + 2] === 0 &&
      annexB[i + 3] === 1
    ) {
      startLen = 4;
    }
    if (startLen > 0) {
      const nalIdx = i + startLen;
      const nalByte = annexB[nalIdx];
      if (nalByte !== undefined && (nalByte & 0x1f) === 7 && nalIdx + 3 < annexB.length) {
        const profile = annexB[nalIdx + 1]!.toString(16).padStart(2, "0");
        const compat = annexB[nalIdx + 2]!.toString(16).padStart(2, "0");
        const level = annexB[nalIdx + 3]!.toString(16).padStart(2, "0");
        return `avc1.${profile}${compat}${level}`;
      }
      i += startLen - 1;
    }
  }
  return "avc1.64002a";
}

export function concatBytes(a: Uint8Array, b: Uint8Array): Uint8Array {
  const out = new Uint8Array(a.byteLength + b.byteLength);
  out.set(a, 0);
  out.set(b, a.byteLength);
  return out;
}

export function codecIdToLabel(codecId: number): string {
  switch (codecId) {
    case CODEC_H264:
      return "H.264";
    case CODEC_H265:
      return "H.265";
    case CODEC_AV1:
      return "AV1";
    case CODEC_OPUS:
      return "Opus";
    default:
      return "OFF";
  }
}

export function sameBytes(a: Uint8Array, b: Uint8Array): boolean {
  return a.length === b.length && a.every((value, index) => value === b[index]);
}
