import {
  choice,
  noul,
  score,
  TypeSafeClient,
  type ChoiceCriteria,
  type JsonValue,
} from "@typesafe-ai/sdk";

export interface ArchitectureDecisionInput {
  readonly topic: string;
  readonly context: string;
  readonly constraints: readonly string[];
  readonly options: Readonly<Record<string, string>>;
}

export interface BuildFailureTriageInput {
  readonly platform: "linux" | "windows" | "android" | "web";
  readonly stage: "configure" | "compile" | "link" | "unit_test" | "soak_test";
  readonly summary: string;
  readonly logExcerpt: string;
  readonly attemptCount: number;
}

export interface BenchmarkGateInput {
  readonly platform: "linux" | "windows";
  readonly transport: "usb_adb" | "usb_ncm" | "wifi_5ghz" | "cellular_5g" | "cellular_4g";
  readonly width: number;
  readonly height: number;
  readonly p50Fps: number;
  readonly p1Fps: number;
  readonly p95LatencyMs: number;
  readonly droppedFramesPct: number;
  readonly bridgeCpuPct: number;
  readonly reconnectMs: number;
  readonly flatMemoryRss: boolean;
}

export async function decideArchitectureOption(
  client: TypeSafeClient,
  input: ArchitectureDecisionInput,
) {
  const criteria: ChoiceCriteria = {};
  for (const [label, desc] of Object.entries(input.options)) {
    criteria[label] = desc;
  }

  const state: Record<string, JsonValue> = {
    project: "XiaScreen (works.dreamteam.xiascreen)",
    invariants: [
      "Modern C++20 data plane (no Rust)",
      "First-class Linux and Windows stability parity",
      "Minimum stable 1080p @ 60fps",
      "100% local $0/month runtime with zero runtime AI API calls",
      "third_party/scrcpy submodule is read-only",
    ],
    topic: input.topic,
    context: input.context,
    constraints: [...input.constraints],
  };

  return client.systemOne({
    state,
    questions: {
      selected: choice(
        "Which option best satisfies XiaScreen's C++20 cross-OS stability, 1080p60 SLA, and plug-and-play goals?",
        criteria,
      ),
      alignment: score("How strongly does the selected option fit XiaScreen's cross-OS C++20 MVP goals?", [
        "poor_fit",
        "acceptable_with_risks",
        "strong_fit",
        "ideal_fit",
      ] as const),
      requiresUserApproval: noul(
        "Does this decision introduce a breaking UX, license, or architectural change that requires asking the user first?",
      ),
    },
  });
}

export async function triageBuildOrTestFailure(
  client: TypeSafeClient,
  input: BuildFailureTriageInput,
) {
  const state: Record<string, JsonValue> = {
    platform: input.platform,
    stage: input.stage,
    summary: input.summary,
    logExcerpt: input.logExcerpt,
    attemptCount: input.attemptCount,
  };

  return client.systemOne({
    state,
    questions: {
      nextAction: choice("What is the best autonomous next step for this failure?", {
        fix_code: "Root cause is in XiaScreen C++20/Kotlin/TS code or CMake config; patch directly",
        adjust_platform_shim: "OS-specific header, timer, socket, or MSVC/GCC divergence; isolate inside platform shim",
        rerun_flake: "Likely transient network/CI flake; rerun once before changing code",
        escalate_to_user: "External permission, missing hardware, or product ambiguity that cannot be resolved locally",
      } as const),
      severity: score("Severity of this failure relative to MVP v0.1 stability:", [
        "minor",
        "moderate",
        "high",
        "blocker",
      ] as const),
      isCrossOsRisk: noul("Is this failure likely to affect Linux/Windows parity if patched naively?"),
    },
  });
}

export async function evaluateBenchmarkGate(
  client: TypeSafeClient,
  input: BenchmarkGateInput,
) {
  const state: Record<string, JsonValue> = {
    platform: input.platform,
    transport: input.transport,
    width: input.width,
    height: input.height,
    p50Fps: input.p50Fps,
    p1Fps: input.p1Fps,
    p95LatencyMs: input.p95LatencyMs,
    droppedFramesPct: input.droppedFramesPct,
    bridgeCpuPct: input.bridgeCpuPct,
    reconnectMs: input.reconnectMs,
    flatMemoryRss: input.flatMemoryRss,
    mvpTargets: {
      minResolution: "1920x1080",
      minP1FpsUsb: 59.5,
      maxP95LatencyMsUsb: 45,
      maxDroppedFramesPctUsb: 0.1,
      maxBridgeCpuPct: 3.0,
      maxReconnectMs: 2000,
    },
  };

  return client.systemOne({
    state,
    questions: {
      verdict: choice("Does this benchmark run pass the XiaScreen 1080p60 SLA gate?", {
        pass: "Meets or exceeds all 1080p60 SLA and stability thresholds",
        tune_pacing: "FPS/latency jitter exceeds target; tune frame pacing or OS timer shim",
        tune_abr: "Bandwidth/drop rate exceeds target; tighten bitrate/codec or buffering policy",
        block: "Fails resolution, leak/RSS, CPU, or reconnect reliability requirements",
      } as const),
      quality: score("Overall 1080p60 streaming stability rating:", [
        "unacceptable",
        "degraded",
        "acceptable",
        "rock_solid",
      ] as const),
      readyToShip: noul("Is this build safe to promote toward the MVP v0.1 release gate?"),
    },
  });
}
