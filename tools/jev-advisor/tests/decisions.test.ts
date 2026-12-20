import assert from "node:assert/strict";
import { describe, it } from "node:test";
import { TypeSafeClient, type Fetch } from "@typesafe-ai/sdk";
import {
  decideArchitectureOption,
  evaluateBenchmarkGate,
  triageBuildOrTestFailure,
} from "../src/decisions.js";

function createMockClient(body: unknown): TypeSafeClient {
  const mockFetch: Fetch = async () =>
    new Response(JSON.stringify(body), {
      status: 200,
      headers: { "content-type": "application/json" },
    });

  return new TypeSafeClient({
    apiKey: "test-key-never-real",
    fetch: mockFetch,
    compression: false,
  });
}

describe("jev-advisor dev decision contracts", () => {
  it("decideArchitectureOption parses typed choice, score, and noul answers", async () => {
    const client = createMockClient({
      model: "jev-latest",
      answers: {
        selected: {
          type: "choice",
          choice: "standalone_asio",
          confidence: 0.94,
          probabilities: { standalone_asio: 0.94, raw_epoll_iocp: 0.06 },
        },
        alignment: {
          type: "score",
          score: 2.9,
          confidence: 0.91,
          legend: {
            "0": "poor_fit",
            "1": "acceptable_with_risks",
            "2": "strong_fit",
            "3": "ideal_fit",
          },
          probabilities: { "0": 0.0, "1": 0.02, "2": 0.16, "3": 0.82 },
        },
        requiresUserApproval: { type: "noul", noul: 0.05 },
      },
      usage: { input_tokens: 180, output_tokens: 0 },
    });

    const res = await decideArchitectureOption(client, {
      topic: "PC Bridge Async I/O",
      context: "Cross-OS Linux and Windows C++20 server",
      constraints: ["No Rust", "Header-only or clean CMake FetchContent"],
      options: {
        standalone_asio: "Use standalone Asio (epoll on Linux, IOCP on Windows)",
        raw_epoll_iocp: "Write separate raw epoll and IOCP loops",
      },
    });

    assert.equal(res.answers.selected.choice, "standalone_asio");
    assert.ok(res.answers.alignment.score > 2.5);
    assert.ok(res.answers.requiresUserApproval.noul < 0.5);
  });

  it("triageBuildOrTestFailure returns structured triage decision", async () => {
    const client = createMockClient({
      model: "jev-latest",
      answers: {
        nextAction: {
          type: "choice",
          choice: "adjust_platform_shim",
          confidence: 0.89,
          probabilities: {
            fix_code: 0.08,
            adjust_platform_shim: 0.89,
            rerun_flake: 0.01,
            escalate_to_user: 0.02,
          },
        },
        severity: {
          type: "score",
          score: 2.0,
          confidence: 0.85,
          legend: { "0": "minor", "1": "moderate", "2": "high", "3": "blocker" },
          probabilities: { "0": 0.0, "1": 0.1, "2": 0.8, "3": 0.1 },
        },
        isCrossOsRisk: { type: "noul", noul: 0.88 },
      },
      usage: { input_tokens: 150, output_tokens: 0 },
    });

    const res = await triageBuildOrTestFailure(client, {
      platform: "windows",
      stage: "compile",
      summary: "Winsock header macro collision with std::min",
      logExcerpt: "error C2589: '(': illegal token on right side of '::'",
      attemptCount: 1,
    });

    assert.equal(res.answers.nextAction.choice, "adjust_platform_shim");
    assert.ok(res.answers.isCrossOsRisk.noul > 0.8);
  });

  it("evaluateBenchmarkGate scores 1080p60 SLA compliance", async () => {
    const client = createMockClient({
      model: "jev-latest",
      answers: {
        verdict: {
          type: "choice",
          choice: "pass",
          confidence: 0.96,
          probabilities: { pass: 0.96, tune_pacing: 0.03, tune_abr: 0.01, block: 0.0 },
        },
        quality: {
          type: "score",
          score: 2.95,
          confidence: 0.94,
          legend: {
            "0": "unacceptable",
            "1": "degraded",
            "2": "acceptable",
            "3": "rock_solid",
          },
          probabilities: { "0": 0.0, "1": 0.0, "2": 0.05, "3": 0.95 },
        },
        readyToShip: { type: "noul", noul: 0.97 },
      },
      usage: { input_tokens: 165, output_tokens: 0 },
    });

    const res = await evaluateBenchmarkGate(client, {
      platform: "linux",
      transport: "usb_adb",
      width: 1920,
      height: 1080,
      p50Fps: 60.0,
      p1Fps: 59.8,
      p95LatencyMs: 31.4,
      droppedFramesPct: 0.02,
      bridgeCpuPct: 1.4,
      reconnectMs: 650,
      flatMemoryRss: true,
    });

    assert.equal(res.answers.verdict.choice, "pass");
    assert.ok(res.answers.readyToShip.noul > 0.9);
  });
});
