#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
STUDIO_DIR="${ROOT_DIR}/stream-template"

show_help() {
  cat <<'EOF'
Usage: ./scripts/run-studio.sh [--dev] [--build-if-missing] [--help]

Launches the integrated XiaScreen PC Studio (Electron UI + local XiaScreen
no-ADB phone receiver + isolated C++20 xiascreen-studio media pipeline).

Options:
  --dev                Run via `npm run dev` (hot reload) instead of built `npm run start`.
  --build-if-missing   Build native C++20 binaries and Electron app if missing before launch.
  --help               Show this help message.

Environment overrides:
  XIASCREEN_BIN         Path to local `xiascreen` receiver binary.
  XIASCREEN_STUDIO_BIN  Path to local `xiascreen-studio` C++20 media helper binary.
  XIASCREEN_HTTP_PORT   Loopback HTTP/WS port for local receiver (default: 8765).
EOF
}

MODE="start"
BUILD_IF_MISSING=0

for arg in "$@"; do
  case "$arg" in
    --dev) MODE="dev" ;;
    --build-if-missing) BUILD_IF_MISSING=1 ;;
    --help|-h) show_help; exit 0 ;;
    *) echo "Unknown option: $arg" >&2; show_help >&2; exit 2 ;;
  esac
done

find_bin() {
  local name="$1"
  for candidate in \
    "${ROOT_DIR}/build/linux-release/pc-bridge/${name}" \
    "${ROOT_DIR}/build/linux-debug/pc-bridge/${name}"; do
    if [[ -x "${candidate}" ]]; then
      printf '%s\n' "${candidate}"
      return 0
    fi
  done
  return 1
}

RECEIVER_BIN="${XIASCREEN_BIN:-$(find_bin xiascreen || true)}"
STUDIO_BIN="${XIASCREEN_STUDIO_BIN:-$(find_bin xiascreen-studio || true)}"

if [[ -z "${RECEIVER_BIN}" || -z "${STUDIO_BIN}" ]]; then
  if [[ "${BUILD_IF_MISSING}" -eq 1 ]]; then
    echo "[run-studio] Building native C++20 binaries (linux-release)..."
    cmake --preset linux-release -DFETCHCONTENT_UPDATES_DISCONNECTED=ON -S "${ROOT_DIR}"
    cmake --build --preset linux-release -j2
    RECEIVER_BIN="${XIASCREEN_BIN:-$(find_bin xiascreen || true)}"
    STUDIO_BIN="${XIASCREEN_STUDIO_BIN:-$(find_bin xiascreen-studio || true)}"
  else
    echo "[run-studio] Note: Native XiaScreen binaries not found under build/linux-{release,debug}/pc-bridge/."
    echo "[run-studio] Studio will start in standalone camera/avatar mode until you build:"
    echo "  cmake --preset linux-release -DFETCHCONTENT_UPDATES_DISCONNECTED=ON && cmake --build --preset linux-release -j2"
  fi
fi

if [[ ! -d "${STUDIO_DIR}/node_modules" ]]; then
  echo "[run-studio] Missing stream-template/node_modules. Install first:" >&2
  echo "  npm --prefix stream-template ci" >&2
  exit 1
fi

if [[ "${MODE}" == "start" && ! -f "${STUDIO_DIR}/out/main/index.js" ]]; then
  if [[ "${BUILD_IF_MISSING}" -eq 1 ]]; then
    echo "[run-studio] Building stream-template Electron app..."
    npm --prefix "${STUDIO_DIR}" run build
  else
    echo "[run-studio] Missing stream-template/out/main/index.js. Build first or pass --build-if-missing:" >&2
    echo "  npm --prefix stream-template run build" >&2
    exit 1
  fi
fi

export XIASCREEN_BIN="${RECEIVER_BIN}"
export XIASCREEN_STUDIO_BIN="${STUDIO_BIN}"

echo "[run-studio] Launching XiaScreen Studio (${MODE})..."
echo "[run-studio]   xiascreen        : ${XIASCREEN_BIN:-<standalone mode>}"
echo "[run-studio]   xiascreen-studio : ${XIASCREEN_STUDIO_BIN:-<standalone mode>}"

exec npm --prefix "${STUDIO_DIR}" run "${MODE}"
