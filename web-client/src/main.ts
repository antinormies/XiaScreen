import { OpusAudioPlayer } from "./audio.js";
import {
  CODEC_AV1,
  CODEC_H264,
  CODEC_H265,
  WS_TYPE_AUDIO,
  WS_TYPE_GEOMETRY,
  WS_TYPE_VIDEO,
  codecIdToLabel,
  concatBytes,
  extractAvcCodecString,
  parseGeometryPayload,
  parseMediaEnvelope,
} from "./protocol.js";

interface StatusMessage {
  readonly type: "status";
  readonly state: "idle" | "connecting" | "streaming" | "reconnecting";
  readonly serial?: string;
  readonly deviceName?: string;
  readonly transport?: string;
  readonly width?: number;
  readonly height?: number;
  readonly videoCodec?: string;
  readonly audioCodec?: string;
  readonly message?: string;
}

const params = new URLSearchParams(window.location.search);
const isObsClean =
  window.location.pathname.startsWith("/obs") || params.get("clean") === "1";
const isTransparentStandby = params.get("transparent") === "1";

const hudEl = document.getElementById("hud") as HTMLElement;
const stageEl = document.getElementById("stage") as HTMLElement;
const canvas = document.getElementById("screen") as HTMLCanvasElement;
const overlayEl = document.getElementById("overlay") as HTMLElement;
const overlayTitleEl = document.getElementById("overlay-title") as HTMLElement;
const overlaySubEl = document.getElementById("overlay-sub") as HTMLElement;
const statusDotEl = document.getElementById("status-dot") as HTMLElement;
const deviceLabelEl = document.getElementById("device-label") as HTMLElement;
const statsLabelEl = document.getElementById("stats-label") as HTMLElement;
const unmuteBadgeEl = document.getElementById("unmute-badge") as HTMLButtonElement;
const muteBtnEl = document.getElementById("btn-mute") as HTMLButtonElement;
const wifiBtnEl = document.getElementById("btn-wifi") as HTMLButtonElement;
const screenOffBtnEl = document.getElementById("btn-screen-off") as HTMLButtonElement;
const backBtnEl = document.getElementById("btn-back") as HTMLButtonElement;
const homeBtnEl = document.getElementById("btn-home") as HTMLButtonElement;
const rotateBtnEl = document.getElementById("btn-rotate") as HTMLButtonElement;

if (isObsClean) {
  document.body.classList.add("obs-clean");
}
if (isTransparentStandby) {
  document.body.classList.add("transparent-standby");
}

const ctx2d = canvas.getContext("2d", { alpha: false, desynchronized: true });

let ws: WebSocket | null = null;
let reconnectTimer: number | null = null;
let reconnectDelayMs = 250;

let videoDecoder: VideoDecoder | null = null;
let videoConfigured = false;
let awaitingKeyframe = true;
let cachedVideoConfig: Uint8Array | null = null;
let currentVideoCodecId = CODEC_H264;
let currentAudioCodecId = 0;
let videoWidth = 1920;
let videoHeight = 1080;
let screenPowerOn = true;

let framesRenderedInWindow = 0;
let bytesReceivedInWindow = 0;
let lastStatsTickMs = performance.now();
let latestFps = 0;
let latestMbps = 0;
let latestTransitMs = 0;
let pointerDown = false;

const audioPlayer = new OpusAudioPlayer(() => {
  if (!isObsClean) {
    unmuteBadgeEl.hidden = false;
  }
});

async function probeHardwareCodecs(): Promise<{ hwHevc: boolean; hwAvc: boolean }> {
  if (typeof VideoDecoder === "undefined" || !VideoDecoder.isConfigSupported) {
    return { hwHevc: false, hwAvc: false };
  }
  const probe = async (codec: string): Promise<boolean> => {
    try {
      const res = await VideoDecoder.isConfigSupported({
        codec,
        codedWidth: 1920,
        codedHeight: 1080,
        hardwareAcceleration: "prefer-hardware",
        optimizeForLatency: true,
      });
      return Boolean(res.supported);
    } catch {
      return false;
    }
  };
  const [hwHevc, hwAvc] = await Promise.all([
    probe("hev1.1.6.L120.90"),
    probe("avc1.64002a"),
  ]);
  return { hwHevc, hwAvc };
}

function setOverlay(visible: boolean, title: string, subtitle: string): void {
  overlayEl.hidden = !visible;
  overlayTitleEl.textContent = title;
  overlaySubEl.textContent = subtitle;
}

function setStatusDot(state: string): void {
  statusDotEl.dataset.state = state;
}

function resetVideoDecoder(): void {
  videoConfigured = false;
  awaitingKeyframe = true;
  if (videoDecoder) {
    try {
      if (videoDecoder.state !== "closed") {
        videoDecoder.close();
      }
    } catch {
      // ignore
    }
    videoDecoder = null;
  }
}

function configureVideoDecoder(codecId: number, configBytes: Uint8Array | null): void {
  if (typeof VideoDecoder === "undefined") {
    setOverlay(true, "WebCodecs Unavailable", "Use Chrome, Edge, or OBS Browser Source (CEF 103+).");
    return;
  }

  resetVideoDecoder();

  let codecString = "avc1.64002a";
  if (codecId === CODEC_H265) {
    codecString = "hev1.1.6.L120.90";
  } else if (codecId === CODEC_AV1) {
    codecString = "av01.0.08M.08";
  } else if (configBytes) {
    codecString = extractAvcCodecString(configBytes);
  }

  videoDecoder = new VideoDecoder({
    output: (frame: VideoFrame) => {
      try {
        if (canvas.width !== frame.displayWidth || canvas.height !== frame.displayHeight) {
          canvas.width = frame.displayWidth;
          canvas.height = frame.displayHeight;
          videoWidth = frame.displayWidth;
          videoHeight = frame.displayHeight;
        }
        ctx2d?.drawImage(frame, 0, 0, canvas.width, canvas.height);
        framesRenderedInWindow++;
        if (!overlayEl.hidden) {
          overlayEl.hidden = true;
        }
      } finally {
        frame.close();
      }
    },
    error: () => {
      videoConfigured = false;
      awaitingKeyframe = true;
      sendJson({ type: "request_reset_video" });
    },
  });

  try {
    videoDecoder.configure({
      codec: codecString,
      codedWidth: videoWidth,
      codedHeight: videoHeight,
      hardwareAcceleration: "prefer-hardware",
      optimizeForLatency: true,
    });
    videoConfigured = true;
    awaitingKeyframe = true;
  } catch {
    videoConfigured = false;
  }
}

function handleVideoPacket(
  isConfig: boolean,
  isKeyframe: boolean,
  ptsUs: number,
  payload: Uint8Array,
): void {
  if (isConfig) {
    cachedVideoConfig = new Uint8Array(payload);
    configureVideoDecoder(currentVideoCodecId, cachedVideoConfig);
    return;
  }

  if (!videoConfigured || !videoDecoder || videoDecoder.state !== "configured") {
    configureVideoDecoder(currentVideoCodecId, cachedVideoConfig);
  }
  if (!videoDecoder || videoDecoder.state !== "configured") {
    return;
  }

  if (awaitingKeyframe && !isKeyframe) {
    return;
  }

  // Keep glass-to-glass latency bounded: drop non-keyframe delta packets if decoder queue backs up
  if (!isKeyframe && videoDecoder.decodeQueueSize > 2) {
    return;
  }

  let data = payload;
  if (isKeyframe && cachedVideoConfig) {
    data = concatBytes(cachedVideoConfig, payload);
  }

  try {
    videoDecoder.decode(
      new EncodedVideoChunk({
        type: isKeyframe ? "key" : "delta",
        timestamp: ptsUs,
        data,
      }),
    );
    if (isKeyframe) {
      awaitingKeyframe = false;
    }
  } catch {
    awaitingKeyframe = true;
  }
}

function handleBinaryMessage(buffer: ArrayBuffer): void {
  bytesReceivedInWindow += buffer.byteLength;
  const env = parseMediaEnvelope(buffer);
  if (!env) {
    return;
  }

  if (env.type === WS_TYPE_GEOMETRY) {
    const geo = parseGeometryPayload(env.payload, env.flags);
    if (geo) {
      videoWidth = geo.width || videoWidth;
      videoHeight = geo.height || videoHeight;
      currentVideoCodecId = geo.videoCodec || currentVideoCodecId;
      currentAudioCodecId = geo.audioCodec;
      if (canvas.width !== videoWidth || canvas.height !== videoHeight) {
        canvas.width = videoWidth;
        canvas.height = videoHeight;
      }
      cachedVideoConfig = null;
      resetVideoDecoder();
    }
    return;
  }

  if (env.type === WS_TYPE_VIDEO) {
    const nowUs = Date.now() * 1000;
    if (env.captureWallUs > 0 && nowUs >= env.captureWallUs) {
      latestTransitMs = Math.min(999, (nowUs - env.captureWallUs) / 1000);
    }
    handleVideoPacket(env.isConfig, env.isKeyframe, env.ptsUs, env.payload);
    return;
  }

  if (env.type === WS_TYPE_AUDIO) {
    if (env.isConfig) {
      audioPlayer.configure(env.payload);
    } else {
      audioPlayer.decodePacket(env.payload, env.ptsUs);
    }
  }
}

function handleStatusMessage(msg: StatusMessage): void {
  setStatusDot(msg.state);
  const name = msg.deviceName || msg.serial || "Waiting for phone";
  const transport = msg.transport ? ` · ${msg.transport.toUpperCase()}` : "";
  deviceLabelEl.textContent = `${name}${transport}`;

  if (msg.state === "idle") {
    resetVideoDecoder();
    audioPlayer.reset();
    setOverlay(
      true,
      "XiaScreen Listening",
      msg.message || "Plug in your Android phone via USB — video & audio start automatically.",
    );
  } else if (msg.state === "connecting") {
    setOverlay(true, "Connecting Phone...", msg.message || `Starting 1080p60 stream on ${name}`);
  } else if (msg.state === "reconnecting") {
    resetVideoDecoder();
    setOverlay(true, "Reconnecting...", msg.message || "Holding OBS source alive while link recovers...");
  } else if (msg.state === "streaming") {
    if (msg.width && msg.height) {
      videoWidth = msg.width;
      videoHeight = msg.height;
    }
  }
}

function sendJson(obj: Record<string, unknown>): void {
  if (ws && ws.readyState === WebSocket.OPEN) {
    ws.send(JSON.stringify(obj));
  }
}

function connectWebSocket(): void {
  if (reconnectTimer !== null) {
    window.clearTimeout(reconnectTimer);
    reconnectTimer = null;
  }

  const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
  const url = `${proto}//${window.location.host}/ws`;
  const socket = new WebSocket(url);
  socket.binaryType = "arraybuffer";
  ws = socket;

  socket.addEventListener("open", async () => {
    reconnectDelayMs = 250;
    const caps = await probeHardwareCodecs();
    sendJson({
      type: "hello",
      mode: isObsClean ? "obs" : "viewer",
      hwHevc: caps.hwHevc,
      hwAvc: caps.hwAvc,
    });
  });

  socket.addEventListener("message", (event: MessageEvent) => {
    if (event.data instanceof ArrayBuffer) {
      handleBinaryMessage(event.data);
      return;
    }
    if (typeof event.data === "string") {
      try {
        const parsed = JSON.parse(event.data) as StatusMessage;
        if (parsed.type === "status") {
          handleStatusMessage(parsed);
        }
      } catch {
        // ignore malformed text frame
      }
    }
  });

  socket.addEventListener("close", () => {
    setStatusDot("reconnecting");
    resetVideoDecoder();
    audioPlayer.reset();
    setOverlay(true, "Waiting for XiaScreen PC Bridge...", "Auto-reconnecting without page refresh...");
    reconnectTimer = window.setTimeout(() => {
      reconnectDelayMs = Math.min(1200, Math.round(reconnectDelayMs * 1.5));
      connectWebSocket();
    }, reconnectDelayMs);
  });

  socket.addEventListener("error", () => {
    socket.close();
  });
}

function canvasPointerCoords(e: PointerEvent | WheelEvent): { x: number; y: number } | null {
  const rect = canvas.getBoundingClientRect();
  if (rect.width <= 0 || rect.height <= 0) {
    return null;
  }
  const relX = (e.clientX - rect.left) / rect.width;
  const relY = (e.clientY - rect.top) / rect.height;
  if (relX < 0 || relX > 1 || relY < 0 || relY > 1) {
    return null;
  }
  return {
    x: Math.round(relX * videoWidth),
    y: Math.round(relY * videoHeight),
  };
}

if (!isObsClean) {
  canvas.addEventListener("pointerdown", (e: PointerEvent) => {
    void audioPlayer.resumeFromGesture().then((ok) => {
      if (ok) unmuteBadgeEl.hidden = true;
    });
    const pt = canvasPointerCoords(e);
    if (!pt) return;
    pointerDown = true;
    canvas.setPointerCapture(e.pointerId);
    sendJson({
      type: "touch",
      action: 0,
      x: pt.x,
      y: pt.y,
      w: videoWidth,
      h: videoHeight,
    });
  });

  canvas.addEventListener("pointermove", (e: PointerEvent) => {
    if (!pointerDown) return;
    const pt = canvasPointerCoords(e);
    if (!pt) return;
    sendJson({
      type: "touch",
      action: 2,
      x: pt.x,
      y: pt.y,
      w: videoWidth,
      h: videoHeight,
    });
  });

  const endTouch = (e: PointerEvent): void => {
    if (!pointerDown) return;
    pointerDown = false;
    const pt = canvasPointerCoords(e) ?? { x: 0, y: 0 };
    sendJson({
      type: "touch",
      action: 1,
      x: pt.x,
      y: pt.y,
      w: videoWidth,
      h: videoHeight,
    });
  };
  canvas.addEventListener("pointerup", endTouch);
  canvas.addEventListener("pointercancel", endTouch);

  canvas.addEventListener(
    "wheel",
    (e: WheelEvent) => {
      e.preventDefault();
      const pt = canvasPointerCoords(e);
      if (!pt) return;
      sendJson({
        type: "scroll",
        x: pt.x,
        y: pt.y,
        w: videoWidth,
        h: videoHeight,
        hScroll: Math.max(-16, Math.min(16, -e.deltaX / 100)),
        vScroll: Math.max(-16, Math.min(16, -e.deltaY / 100)),
      });
    },
    { passive: false },
  );

  unmuteBadgeEl.addEventListener("click", async () => {
    const ok = await audioPlayer.resumeFromGesture();
    if (ok) {
      unmuteBadgeEl.hidden = true;
    }
  });

  muteBtnEl.addEventListener("click", async () => {
    await audioPlayer.resumeFromGesture();
    unmuteBadgeEl.hidden = true;
    const nextMuted = !audioPlayer.isMuted();
    audioPlayer.setMuted(nextMuted);
    muteBtnEl.textContent = nextMuted ? "Unmute" : "Mute";
  });

  wifiBtnEl.addEventListener("click", () => {
    sendJson({ type: "switch_wifi" });
  });

  screenOffBtnEl.addEventListener("click", () => {
    screenPowerOn = !screenPowerOn;
    sendJson({ type: "display_power", on: screenPowerOn });
    screenOffBtnEl.textContent = screenPowerOn ? "Screen Off" : "Screen On";
  });

  backBtnEl.addEventListener("click", () => sendJson({ type: "back" }));
  homeBtnEl.addEventListener("click", () => sendJson({ type: "keycode", keycode: 3 }));
  rotateBtnEl.addEventListener("click", () => sendJson({ type: "rotate" }));
}

window.setInterval(() => {
  const now = performance.now();
  const dtSec = Math.max(0.001, (now - lastStatsTickMs) / 1000);
  latestFps = framesRenderedInWindow / dtSec;
  latestMbps = (bytesReceivedInWindow * 8) / (dtSec * 1_000_000);
  framesRenderedInWindow = 0;
  bytesReceivedInWindow = 0;
  lastStatsTickMs = now;

  if (!isObsClean) {
    const vCodec = codecIdToLabel(currentVideoCodecId);
    const aCodec = codecIdToLabel(currentAudioCodecId);
    const q = videoDecoder ? videoDecoder.decodeQueueSize : 0;
    statsLabelEl.textContent =
      `${videoWidth}x${videoHeight} · ${latestFps.toFixed(1)} fps · ${latestMbps.toFixed(1)} Mbps · ` +
      `${vCodec}/${aCodec} · bridge ${latestTransitMs.toFixed(1)} ms (q=${q})`;
  }
}, 1000);

// Keep stage clean if user opens OBS URL directly
if (isObsClean) {
  hudEl.hidden = true;
  unmuteBadgeEl.hidden = true;
  stageEl.style.height = "100vh";
}

connectWebSocket();
