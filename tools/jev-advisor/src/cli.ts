import { readFileSync } from "node:fs";
import { TypeSafeClient } from "@typesafe-ai/sdk";
import {
  decideArchitectureOption,
  evaluateBenchmarkGate,
  triageBuildOrTestFailure,
  type ArchitectureDecisionInput,
  type BenchmarkGateInput,
  type BuildFailureTriageInput,
} from "./decisions.js";
import { resolveTypeSafeApiKey } from "./env.js";

function readStdinJson<T>(): T {
  const raw = readFileSync(0, "utf8").trim();
  if (!raw) {
    throw new Error("Expected JSON payload on stdin.");
  }
  return JSON.parse(raw) as T;
}

async function main(): Promise<void> {
  const mode = process.argv[2];
  if (!mode || !["arch", "triage", "benchmark"].includes(mode)) {
    console.error("Usage: jev-advisor <arch|triage|benchmark> < payload.json");
    process.exit(2);
  }

  const apiKey = resolveTypeSafeApiKey();
  if (!apiKey) {
    console.error("TYPESAFE_API_KEY is not configured in environment or local untracked env file.");
    process.exit(1);
  }

  const client = new TypeSafeClient({ apiKey, timeout: 10_000 });

  if (mode === "arch") {
    const payload = readStdinJson<ArchitectureDecisionInput>();
    const result = await decideArchitectureOption(client, payload);
    console.log(JSON.stringify(result, null, 2));
    return;
  }

  if (mode === "triage") {
    const payload = readStdinJson<BuildFailureTriageInput>();
    const result = await triageBuildOrTestFailure(client, payload);
    console.log(JSON.stringify(result, null, 2));
    return;
  }

  const payload = readStdinJson<BenchmarkGateInput>();
  const result = await evaluateBenchmarkGate(client, payload);
  console.log(JSON.stringify(result, null, 2));
}

main().catch((err: unknown) => {
  const message = err instanceof Error ? err.message : String(err);
  console.error(`jev-advisor error: ${message}`);
  process.exit(1);
});
