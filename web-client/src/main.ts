import { OpusAudioPlayer, type PlaybackState } from "./audio.js";
import {
  CODEC_AV1,
  CODEC_H264,
  CODEC_H265,
  CODEC_OPUS,
  WS_TYPE_AUDIO,
  WS_TYPE_GEOMETRY,
  WS_TYPE_VIDEO,
  codecIdToLabel,
  parseGeometryPayload,
  parseMediaEnvelope,
} from "./protocol.js";
import { StreamStats, isBridgeState, startsStreamEpoch, type BridgeState, type StreamReading } from "./stats.js";
import { ViewerVideo, type VideoIssue } from "./video.js";

interface StatusMessage {
  readonly type?: unknown;
  readonly state?: unknown;
  readonly serial?: unknown;
  readonly transport?: unknown;
  readonly width?: unknown;
  readonly height?: unknown;
  readonly videoCodec?: unknown;
  readonly audioCodec?: unknown;
  readonly message?: unknown;
}

const params = new URLSearchParams(window.location.search);
const isObsClean = window.location.pathname.startsWith("/obs") || params.get("clean") === "1";
const showMonitor = !isObsClean || params.get("stats") === "1";

function element<T extends HTMLElement>(id: string): T {
  const node = document.getElementById(id);
  if (!node) throw new Error(`Missing viewer element: ${id}`);
  return node as T;
}

const hud = element("hud");
const canvas = element<HTMLCanvasElement>("screen");
const overlay = element("overlay");
const overlayTitle = element("overlay-title");
const overlaySubtitle = element("overlay-sub");
const statusDot = element("status-dot");
const connectionStatus = element("connection-status");
const connectionNotice = element("connection-notice");
const monitor = element("monitor");
const monitorState = element("monitor-state");
const statsPanel = element("stats-panel");
const statsBtn = element<HTMLButtonElement>("btn-stats");
const enableAudioBtn = element<HTMLButtonElement>("enable-audio");
const muteBtn = element<HTMLButtonElement>("btn-mute");
const resolutionValue = element("stats-resolution");
const fpsValue = element("stats-fps");
const bitrateValue = element("stats-bitrate");
const connectionValue = element("stats-connection");
const audioValue = element("stats-audio");
const pairBtnEl = element<HTMLButtonElement>("btn-pair");
const screenOffBtnEl = element<HTMLButtonElement>("btn-screen-off");
const backBtnEl = element<HTMLButtonElement>("btn-back");
const homeBtnEl = element<HTMLButtonElement>("btn-home");
const rotateBtnEl = element<HTMLButtonElement>("btn-rotate");

hud.hidden = isObsClean;
monitor.hidden = !showMonitor;
document.body.classList.toggle("obs-clean", isObsClean);
document.body.classList.toggle("transparent-standby", params.get("transparent") === "1");

const ctx2d = canvas.getContext("2d", { alpha: false, desynchronized: true });
const statWindow = new StreamStats(performance.now());
const audioPlayer = new OpusAudioPlayer(renderAudio);
let ws: WebSocket | null = null;
let reconnectTimer: number | null = null;
let reconnectDelayMs = 250;
let bridgeState: BridgeState | null = null;
let videoIssue: VideoIssue | null = null;
let sourceSerial = "";
let transport = "";
let videoCodec = 0;
let videoWidth = 0;
let videoHeight = 0;
let audioTrack: "opus" | "disabled" | null = null;
let hasDrawn = false;
let screenPowerOn = true;
let pointerDown = false;

const unknownReading: StreamReading = { resolution: null, displayedFps: null, incomingMbps: null };
const video = new ViewerVideo(drawFrame, (issue) => {
  videoIssue = issue;
  renderConnectionState();
}, () => sendJson({ type: "request_reset_video" }));

function drawFrame(frame: VideoFrame): void {
  if (!ctx2d) {
    videoIssue = "unavailable";
    renderConnectionState();
    return;
  }
  if (canvas.width !== frame.displayWidth || canvas.height !== frame.displayHeight) {
    canvas.width = frame.displayWidth;
    canvas.height = frame.displayHeight;
  }
  try {
    ctx2d.drawImage(frame, 0, 0, canvas.width, canvas.height);
  } catch {
    return;
  }
  if (showMonitor) statWindow.recordDraw(canvas.width, canvas.height);
  if (!hasDrawn || videoIssue) {
    hasDrawn = true;
    videoIssue = null;
    renderConnectionState();
  }
}

function renderConnectionState(): void {
  let caption = "Waiting for phone";
  let title = "XiaScreen Listening";
  let subtitle = "Open Pair Phone (/pair) to scan the QR code or connect via USB — no Developer options required.";
  if (videoIssue) {
    caption = "Video unavailable";
    title = "Video unavailable";
    subtitle = videoIssue === "unsupported"
      ? "This browser cannot decode the stream's video format."
      : videoIssue === "decode-error"
        ? "The video decoder stopped. Reload the viewer to retry."
        : "Open this viewer in a browser with WebCodecs and Canvas support.";
  } else if (hasDrawn) {
    caption = "Live";
  } else if (bridgeState === "reconnecting") {
    caption = "Reconnecting";
    title = "Reconnecting";
    subtitle = "Waiting for the stream to recover.";
  } else if (bridgeState === "connecting" || bridgeState === "streaming") {
    caption = "Waiting for video";
    title = "Connecting";
    subtitle = "Waiting for the first displayable frame.";
  }

  if (caption !== connectionStatus.textContent) {
    connectionStatus.textContent = caption;
    monitorState.textContent = caption;
  }
  statusDot.dataset.state = videoIssue ? "error" : hasDrawn ? "streaming" : bridgeState ?? "idle";
  overlay.hidden = hasDrawn && !videoIssue;
  overlayTitle.textContent = title;
  overlaySubtitle.textContent = subtitle;
}

function renderReading(reading: StreamReading): void {
  if (!showMonitor) return;
  const { resolution, displayedFps, incomingMbps } = reading;
  resolutionValue.textContent = resolution ? `${resolution.width} × ${resolution.height}` : "—";
  fpsValue.textContent = displayedFps === null ? "—" : displayedFps.toFixed(1);
  bitrateValue.textContent = incomingMbps === null ? "—" : `${incomingMbps.toFixed(2)} Mbps`;
  const connection = transport === "usb" ? "USB" : transport === "wifi" ? "Wi-Fi" : "";
  const codec = videoCodec ? codecIdToLabel(videoCodec) : "";
  connectionValue.textContent = [connection, codec].filter(Boolean).join(" · ") || "—";
  renderAudio();
}

const audioLabels: Record<PlaybackState, string> = {
  waiting: "Waiting",
  disabled: "Disabled",
  blocked: "Enable audio",
  muted: "Muted",
  playing: "Playing",
  quiet: "Quiet",
  unavailable: "Unavailable",
};

function renderAudio(): void {
  if (!showMonitor) return;
  const state = !audioTrack ? "waiting" : audioPlayer.state(performance.now());
  audioValue.textContent = audioTrack === "opus" ? `Opus · ${audioLabels[state]}` : audioLabels[state];
  enableAudioBtn.hidden = state !== "blocked";
  muteBtn.hidden = !audioTrack || state === "disabled" || state === "blocked" || state === "unavailable";
  if (!muteBtn.hidden) {
    const muted = audioPlayer.isMuted();
    muteBtn.textContent = muted ? "Unmute" : "Mute";
  }
}

function resetMedia(): void {
  video.reset();
  audioTrack = null;
  audioPlayer.reset();
  statWindow.reset(performance.now());
  hasDrawn = false;
  videoIssue = null;
  videoCodec = 0;
  transport = "";
  videoWidth = 0;
  videoHeight = 0;
  pointerDown = false;
  ctx2d?.clearRect(0, 0, canvas.width, canvas.height);
  connectionNotice.hidden = true;
}

function updateVideoFormat(width: number, height: number, codec: number): void {
  if (!Number.isSafeInteger(width) || !Number.isSafeInteger(height) ||
      width <= 0 || height <= 0 || !codec) return;
  if (!video.updateFormat(width, height, codec)) return;
  videoWidth = width;
  videoHeight = height;
  videoCodec = codec;
  hasDrawn = false;
  videoIssue = null;
  statWindow.reset(performance.now());
  renderReading(unknownReading);
  renderConnectionState();
}

function updateAudioTrack(track: "opus" | "disabled"): void {
  if (track === audioTrack) return;
  audioTrack = track;
  audioPlayer.setDisabled(track === "disabled");
  renderAudio();
}

function handleBinaryMessage(buffer: ArrayBuffer): void {
  if (bridgeState === "idle" || bridgeState === "reconnecting") return;
  const packet = parseMediaEnvelope(buffer);
  if (!packet) return;

  if (packet.type === WS_TYPE_GEOMETRY) {
    const geometry = parseGeometryPayload(packet.payload, packet.flags);
    if (!geometry) return;
    updateVideoFormat(geometry.width, geometry.height, geometry.videoCodec);
    if (geometry.audioCodec === CODEC_OPUS) updateAudioTrack("opus");
  } else if (packet.type === WS_TYPE_VIDEO) {
    if (packet.isConfig) {
      video.configure(packet.payload);
    } else {
      if (showMonitor) statWindow.recordVideoBytes(packet.payload.byteLength);
      video.receive(packet.payload, packet.ptsUs, packet.isKeyframe);
    }
  } else if (packet.type === WS_TYPE_AUDIO) {
    if (packet.isConfig) {
      updateAudioTrack("opus");
      audioPlayer.configure(packet.payload);
    } else {
      audioPlayer.decodePacket(packet.payload, packet.ptsUs);
    }
  }
}

function videoCodecFromStatus(codec: unknown): number {
  if (codec === "h264") return CODEC_H264;
  if (codec === "h265") return CODEC_H265;
  if (codec === "av1") return CODEC_AV1;
  return 0;
}

function handleStatusMessage(message: StatusMessage): void {
  if (message.type !== "status" || !isBridgeState(message.state)) return;
  const next = message.state;
  const serial = typeof message.serial === "string" ? message.serial : "";
  const link = message.transport === "usb" || message.transport === "wifi" ? message.transport : "";
  const changedSource = Boolean((sourceSerial && serial && sourceSerial !== serial) ||
    (transport && link && transport !== link));
  const reset = startsStreamEpoch(bridgeState, next, changedSource);
  if (reset) resetMedia();
  bridgeState = next;
  sourceSerial = serial;
  transport = next === "idle" || next === "reconnecting" ? "" : link || transport;

  if (next === "connecting" || next === "streaming") {
    if (!videoWidth && typeof message.width === "number" && typeof message.height === "number") {
      updateVideoFormat(message.width, message.height, videoCodecFromStatus(message.videoCodec));
    }
    if (message.audioCodec === "opus" || message.audioCodec === "disabled") {
      updateAudioTrack(message.audioCodec);
    }
  }

  if (typeof message.message === "string" && message.message.startsWith("Wi-Fi ready")) {
    connectionNotice.textContent = "Wi-Fi ready. You can unplug USB.";
    connectionNotice.hidden = false;
  } else if (typeof message.message === "string" && message.message.startsWith("Wi-Fi switch failed")) {
    connectionNotice.textContent = "Wi-Fi handoff failed. Check the network and retry.";
    connectionNotice.hidden = false;
  }
  if (reset) renderReading(unknownReading);
  renderConnectionState();
}

function sendJson(obj: Record<string, unknown>): void {
  if (ws?.readyState === WebSocket.OPEN) ws.send(JSON.stringify(obj));
}

function connectWebSocket(): void {
  if (reconnectTimer !== null) {
    window.clearTimeout(reconnectTimer);
    reconnectTimer = null;
  }

  const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
  const socket = new WebSocket(`${proto}//${window.location.host}/ws`);
  socket.binaryType = "arraybuffer";
  ws = socket;

  socket.addEventListener("open", () => {
    if (ws === socket) reconnectDelayMs = 250;
    // The bridge sends cached headers on join and requests a fresh keyframe itself.
  });

  socket.addEventListener("message", (event: MessageEvent<unknown>) => {
    if (ws !== socket) return;
    if (event.data instanceof ArrayBuffer) {
      handleBinaryMessage(event.data);
    } else if (typeof event.data === "string") {
      try {
        const message: unknown = JSON.parse(event.data);
        if (message && typeof message === "object") handleStatusMessage(message);
      } catch {
        // Ignore malformed status messages.
      }
    }
  });

  socket.addEventListener("close", () => {
    if (ws !== socket) return;
    ws = null;
    resetMedia();
    bridgeState = "reconnecting";
    transport = "";
    sourceSerial = "";
    renderReading(unknownReading);
    renderConnectionState();
    reconnectTimer = window.setTimeout(() => {
      reconnectDelayMs = Math.min(1200, Math.round(reconnectDelayMs * 1.5));
      // Permit the fresh socket's first metadata while it bootstraps.
      bridgeState = null;
      connectWebSocket();
    }, reconnectDelayMs);
  });

  socket.addEventListener("error", () => socket.close());
}

if (showMonitor) {
  let statsVisible = params.get("stats") !== "0";
  const updateStatsVisibility = (): void => {
    statsPanel.hidden = !statsVisible;
    statsBtn.setAttribute("aria-expanded", String(statsVisible));
    statsBtn.textContent = statsVisible ? "Hide stats" : "Show stats";
  };
  updateStatsVisibility();
  statsBtn.addEventListener("click", () => {
    statsVisible = !statsVisible;
    updateStatsVisibility();
  });

  enableAudioBtn.addEventListener("click", () => {
    // Resume within the browser's user activation, without toggling mute.
    void audioPlayer.resumeFromGesture();
  });
  muteBtn.addEventListener("click", () => {
    if (audioPlayer.isMuted()) {
      audioPlayer.setMuted(false);
      void audioPlayer.resumeFromGesture();
    } else if (audioPlayer.state(performance.now()) === "blocked") {
      void audioPlayer.resumeFromGesture();
    } else {
      audioPlayer.setMuted(true);
    }
  });

  window.setInterval(() => renderReading(statWindow.sample(performance.now())), 1000);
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

  pairBtnEl.addEventListener("click", () => {
    window.open("/pair", "_blank", "noopener");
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

renderConnectionState();
connectWebSocket();
