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
  readonly listening?: unknown;
  readonly serial?: unknown;
  readonly transport?: unknown;
  readonly width?: unknown;
  readonly height?: unknown;
  readonly videoCodec?: unknown;
  readonly audioCodec?: unknown;
  readonly message?: unknown;
}

const params = new URLSearchParams(window.location.search);
const isObsRoute = window.location.pathname.startsWith("/obs");
const statsOptIn = params.get("stats") === "1";
const isObsClean = isObsRoute || params.get("clean") === "1";
const showMonitor = !isObsClean || statsOptIn;

function element<T extends HTMLElement>(id: string): T {
  const node = document.getElementById(id);
  if (!node) throw new Error(`Missing viewer element: ${id}`);
  return node as T;
}

function svgElement<T extends SVGElement>(id: string): T {
  const node = document.getElementById(id);
  if (!node) throw new Error(`Missing viewer element: ${id}`);
  return node as unknown as T;
}

const sidebar = element("sidebar");
const sidebarToggleBtn = element<HTMLButtonElement>("btn-sidebar");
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
const fpsSparkLine = svgElement<SVGPathElement>("spark-fps-line");
const fpsSparkArea = svgElement<SVGPathElement>("spark-fps-area");
const fpsSparkEmpty = element("spark-fps-empty");
const bitrateSparkLine = svgElement<SVGPathElement>("spark-bitrate-line");
const bitrateSparkArea = svgElement<SVGPathElement>("spark-bitrate-area");
const bitrateSparkEmpty = element("spark-bitrate-empty");
const pairBtnEl = element<HTMLButtonElement>("btn-pair");
const screenOffBtnEl = element<HTMLButtonElement>("btn-screen-off");
const backBtnEl = element<HTMLButtonElement>("btn-back");
const homeBtnEl = element<HTMLButtonElement>("btn-home");
const rotateBtnEl = element<HTMLButtonElement>("btn-rotate");

monitor.hidden = !showMonitor;
document.body.classList.toggle("obs-clean", isObsClean);
document.body.classList.toggle("transparent-standby", params.get("transparent") === "1");

let sidebarVisible = showMonitor;
function applySidebarVisibility(): void {
  sidebar.hidden = !sidebarVisible;
  sidebarToggleBtn.setAttribute("aria-expanded", String(sidebarVisible));
  sidebarToggleBtn.setAttribute("aria-label", sidebarVisible ? "Hide sidebar (F3)" : "Show sidebar (F3)");
  sidebarToggleBtn.title = sidebarVisible ? "Hide sidebar (F3)" : "Show sidebar (F3)";
}
applySidebarVisibility();
sidebarToggleBtn.addEventListener("click", () => {
  sidebarVisible = !sidebarVisible;
  applySidebarVisibility();
});
window.addEventListener("keydown", (event: KeyboardEvent) => {
  if (isObsClean || event.repeat || event.key !== "F3" || event.altKey || event.ctrlKey || event.metaKey) return;
  const target = event.target;
  if (target instanceof HTMLElement && (target.isContentEditable || /^(INPUT|TEXTAREA|SELECT)$/.test(target.tagName))) {
    return;
  }
  event.preventDefault();
  sidebarVisible = !sidebarVisible;
  applySidebarVisibility();
});

function setButtonLabel(button: HTMLButtonElement, text: string): void {
  const label = button.querySelector<HTMLElement>("[data-label]");
  if (label) label.textContent = text;
  else button.textContent = text;
}

const SPARK_WIDTH = 300;
const SPARK_HEIGHT = 64;
const SPARK_PAD = 6;
const HISTORY_LIMIT = 40;
const fpsHistory: number[] = [];
const bitrateHistory: number[] = [];

function renderSparkline(
  line: SVGPathElement,
  area: SVGPathElement,
  empty: HTMLElement,
  samples: readonly number[],
  floor: number,
): void {
  if (samples.length === 0) {
    line.setAttribute("d", "");
    area.setAttribute("d", "");
    empty.hidden = false;
    return;
  }
  const finite = samples.filter((value) => Number.isFinite(value));
  const max = Math.max(floor, ...finite);
  const usableW = SPARK_WIDTH - SPARK_PAD * 2;
  const usableH = SPARK_HEIGHT - SPARK_PAD * 2;
  const step = usableW / Math.max(1, samples.length - 1);
  const points = samples.map((value, index) => {
    const safe = Number.isFinite(value) ? Math.max(0, Math.min(max, value)) : 0;
    return {
      x: SPARK_PAD + index * step,
      y: SPARK_HEIGHT - SPARK_PAD - (safe / max) * usableH,
    };
  });
  const first = points[0]!;
  const last = points[points.length - 1]!;
  const path = points.length === 1
    ? `M ${first.x.toFixed(2)} ${first.y.toFixed(2)} l 0.01 0`
    : points.map((point, index) =>
      `${index === 0 ? "M" : "L"} ${point.x.toFixed(2)} ${point.y.toFixed(2)}`).join(" ");
  const baseline = SPARK_HEIGHT - SPARK_PAD;
  line.setAttribute("d", path);
  area.setAttribute("d", `${path} L ${last.x.toFixed(2)} ${baseline.toFixed(2)} L ${first.x.toFixed(2)} ${baseline.toFixed(2)} Z`);
  empty.hidden = true;
}

function clearSparkHistory(): void {
  fpsHistory.length = 0;
  bitrateHistory.length = 0;
  renderSparkline(fpsSparkLine, fpsSparkArea, fpsSparkEmpty, fpsHistory, 1);
  renderSparkline(bitrateSparkLine, bitrateSparkArea, bitrateSparkEmpty, bitrateHistory, 0.25);
}

const ctx2d = canvas.getContext("2d", { alpha: false, desynchronized: true });
const statWindow = new StreamStats(performance.now());
const audioPlayer = new OpusAudioPlayer(renderAudio);
let ws: WebSocket | null = null;
let reconnectTimer: number | null = null;
let reconnectDelayMs = 250;
let bridgeState: BridgeState | null = null;
let listening: boolean | undefined;
let listenerBusy = false;
const listenerActions = ["connect", "reconnect", "check", "disconnect"] as const;

function updateListenerControls(): void {
  for (const action of listenerActions) {
    const button = element<HTMLButtonElement>("btn-" + action);
    button.hidden = listening === undefined || isObsClean;
    button.disabled = listenerBusy || (action === "connect" ? Boolean(listening) : action !== "check" && !listening);
  }
  for (const button of [screenOffBtnEl, backBtnEl, homeBtnEl, rotateBtnEl]) {
    button.hidden = listening !== undefined;
  }
}

async function controlListener(action: typeof listenerActions[number]): Promise<void> {
  if (listenerBusy || listening === undefined) return;
  listenerBusy = true;
  updateListenerControls();
  connectionNotice.hidden = false;
  connectionNotice.textContent = action === "check" ? "Checking connection…" :
    action === "reconnect" ? "Reconnecting…" : action === "connect" ? "Connecting…" : "Disconnecting…";
  try {
    const check = action === "check";
    const res = await fetch(check ? "/health" : "/api/pair/" + action, {
      method: check ? "GET" : "POST", cache: "no-store", signal: AbortSignal.timeout(8000),
    });
    if (!res.ok) throw new Error();
    const health = await res.json() as { listening?: boolean; state?: string; directTlsPort?: number };
    if (typeof health.listening !== "boolean") throw new Error();
    connectionNotice.textContent = !health.listening ? "Listener off" :
      health.state === "streaming" ? "Receiving video" : health.state === "connecting" ?
        "Phone connected" : "Listening on port " + health.directTlsPort;
  } catch {
    connectionNotice.textContent = "Receiver request failed. Check the local port and retry.";
  } finally {
    listenerBusy = false;
    updateListenerControls();
  }
}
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
  let caption = "Listening for phone";
  let title = "XiaScreen Listening";
  let subtitle = "Select Pair Phone and scan the QR code, or connect via USB.";
  if (listening === undefined && bridgeState === null) {
    caption = "Connecting to receiver";
    title = "Connecting to receiver";
    subtitle = "Waiting for the local receiver status.";
  } else if (listening === false && bridgeState === "idle") {
    caption = "Disconnected";
    title = "Phone listener off";
    subtitle = "Select Connect on the PC to receive a phone.";
  } else if (videoIssue) {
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
  bitrateValue.textContent = incomingMbps === null ? "—" : incomingMbps.toFixed(2);
  if (displayedFps !== null && Number.isFinite(displayedFps)) {
    fpsHistory.push(displayedFps);
    if (fpsHistory.length > HISTORY_LIMIT) fpsHistory.shift();
  }
  if (incomingMbps !== null && Number.isFinite(incomingMbps)) {
    bitrateHistory.push(incomingMbps);
    if (bitrateHistory.length > HISTORY_LIMIT) bitrateHistory.shift();
  }
  renderSparkline(fpsSparkLine, fpsSparkArea, fpsSparkEmpty, fpsHistory, 1);
  renderSparkline(bitrateSparkLine, bitrateSparkArea, bitrateSparkEmpty, bitrateHistory, 0.25);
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
  if (!audioTrack) {
    audioValue.textContent = "—";
    enableAudioBtn.hidden = true;
    muteBtn.hidden = true;
    return;
  }
  const state = audioPlayer.state(performance.now());
  audioValue.textContent = audioTrack === "opus" ? `Opus · ${audioLabels[state]}` : audioLabels[state];
  enableAudioBtn.hidden = state !== "blocked";
  muteBtn.hidden = state === "disabled" || state === "blocked" || state === "unavailable";
  if (!muteBtn.hidden) {
    const muted = audioPlayer.isMuted();
    setButtonLabel(muteBtn, muted ? "Unmute" : "Mute");
  }
}

function resetMedia(): void {
  video.reset();
  audioTrack = null;
  audioPlayer.reset();
  statWindow.reset(performance.now());
  clearSparkHistory();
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
  clearSparkHistory();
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
  listening = typeof message.listening === "boolean" ? message.listening : undefined;
  updateListenerControls();
  if (!listenerBusy) connectionNotice.hidden = true;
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
    listening = undefined;
    updateListenerControls();
    connectionNotice.hidden = true;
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
    setButtonLabel(statsBtn, statsVisible ? "Hide stats" : "Show stats");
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

  for (const action of listenerActions) {
    element("btn-" + action).addEventListener("click", () => void controlListener(action));
  }

  pairBtnEl.addEventListener("click", () => {
    window.open("/pair", "_blank", "noopener");
  });

  screenOffBtnEl.addEventListener("click", () => {
    screenPowerOn = !screenPowerOn;
    sendJson({ type: "display_power", on: screenPowerOn });
    setButtonLabel(screenOffBtnEl, screenPowerOn ? "Screen Off" : "Screen On");
  });

  backBtnEl.addEventListener("click", () => sendJson({ type: "back" }));
  homeBtnEl.addEventListener("click", () => sendJson({ type: "keycode", keycode: 3 }));
  rotateBtnEl.addEventListener("click", () => sendJson({ type: "rotate" }));
}

renderConnectionState();
connectWebSocket();
