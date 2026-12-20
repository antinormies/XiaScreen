import { readFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";

function parseEnvKey(contents: string, targetKey: string): string | undefined {
  for (const rawLine of contents.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith("#")) {
      continue;
    }
    const normalized = line.startsWith("export ") ? line.slice("export ".length).trim() : line;
    const eqIndex = normalized.indexOf("=");
    if (eqIndex <= 0) {
      continue;
    }
    const key = normalized.slice(0, eqIndex).trim();
    if (key !== targetKey) {
      continue;
    }
    let value = normalized.slice(eqIndex + 1).trim();
    if (
      (value.startsWith("\"") && value.endsWith("\"")) ||
      (value.startsWith("'") && value.endsWith("'"))
    ) {
      value = value.slice(1, -1);
    }
    if (value.length > 0) {
      return value;
    }
  }
  return undefined;
}

/**
 * Resolves TYPESAFE_API_KEY from process.env or local untracked env files.
 * Never logs or returns key metadata in error messages.
 */
export function resolveTypeSafeApiKey(extraSearchPaths: readonly string[] = []): string | undefined {
  const fromEnv = process.env.TYPESAFE_API_KEY?.trim();
  if (fromEnv) {
    return fromEnv;
  }

  const candidatePaths = [
    ...extraSearchPaths,
    join(process.cwd(), ".env"),
    join(homedir(), ".config", "opencode", "typesafe.env"),
  ];

  // Fallback for sandboxed HOME overrides pointing inside ~/.local/share/...
  const realUserHome = process.env.USER ? join("/home", process.env.USER) : undefined;
  if (realUserHome && realUserHome !== homedir()) {
    candidatePaths.push(join(realUserHome, ".config", "opencode", "typesafe.env"));
  }

  for (const filePath of candidatePaths) {
    try {
      const contents = readFileSync(filePath, "utf8");
      const found = parseEnvKey(contents, "TYPESAFE_API_KEY");
      if (found) {
        return found;
      }
    } catch {
      // Ignore missing or unreadable fallback env files.
    }
  }

  return undefined;
}
