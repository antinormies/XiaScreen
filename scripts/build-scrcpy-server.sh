#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="${1:-$REPO_ROOT/build/scrcpy}"

export ANDROID_HOME="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
if [[ ! -d "$ANDROID_HOME/platforms" && -d "/home/${USER:-dani}/Android/Sdk/platforms" ]]; then
  export ANDROID_HOME="/home/${USER:-dani}/Android/Sdk"
fi

if [[ ! -d "$ANDROID_HOME/platforms" ]]; then
  echo "Error: Android SDK not found. Set ANDROID_HOME or ANDROID_SDK_ROOT." >&2
  exit 1
fi

if [[ -z "${ANDROID_PLATFORM:-}" ]]; then
  for cand in 37.2 37.1 37.0 36.1 36 35 34; do
    if [[ -d "$ANDROID_HOME/platforms/android-$cand" ]]; then
      export ANDROID_PLATFORM="$cand"
      break
    fi
  done
fi

if [[ -z "${ANDROID_BUILD_TOOLS:-}" ]]; then
  export ANDROID_BUILD_TOOLS="$(ls -1 "$ANDROID_HOME/build-tools" | sort -V | tail -n 1)"
fi

mkdir -p "$OUT_DIR"
export BUILD_DIR="$OUT_DIR"

echo "Building scrcpy-server v5.1 (read-only submodule) -> $OUT_DIR/scrcpy-server"
bash "$REPO_ROOT/third_party/scrcpy/server/build_without_gradle.sh"
ls -lh "$OUT_DIR/scrcpy-server"
