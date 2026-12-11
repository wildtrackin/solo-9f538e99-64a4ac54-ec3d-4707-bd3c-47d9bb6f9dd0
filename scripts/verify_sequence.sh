#!/usr/bin/env bash
# Reproduce and verify the flow-distribution console acceptance sequence.
#
# Usage:
#   scripts/verify_sequence.sh [OUTPUT_DIR]
#
# Output directory defaults to $SOLO_CHECK_OUTPUT_DIR when set, otherwise to a
# fresh mktemp directory under /tmp/solo-check.XXXXXXXX.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUTPUT_DIR="${1:-${SOLO_CHECK_OUTPUT_DIR:-}}"
if [[ -z "$OUTPUT_DIR" ]]; then
  OUTPUT_DIR="$(mktemp -d /tmp/solo-check.XXXXXXXX)"
fi
mkdir -p "$OUTPUT_DIR"

BIN="$OUTPUT_DIR/flow-console"
STATE_FILE="$OUTPUT_DIR/state.bin"
SERVER_LOG="$OUTPUT_DIR/server.log"

echo "[verify] workspace root: $ROOT"
echo "[verify] output dir:     $OUTPUT_DIR"

if ! command -v g++ >/dev/null 2>&1; then
  echo "[verify] ERROR: g++ is required for the local verification build." >&2
  echo "[verify] Alternatively start the service with: docker compose up --build" >&2
  exit 127
fi

echo "[verify] compiling C++ console..."
g++ -std=c++20 -O3 -ffast-math -fno-finite-math-only \
  -Wall -Wextra -Wno-unused-parameter \
  -I"$ROOT/src" \
  "$ROOT/src/main.cpp" -o "$BIN"

echo "[verify] running built-in deterministic anchor sequence..."
"$BIN" check --output "$OUTPUT_DIR/cli-sequence.txt" | tee "$OUTPUT_DIR/cli-console.txt"

PORT="${VERIFY_PORT:-}"
if [[ -z "$PORT" ]]; then
  PORT="$(python3 -I -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()')"
fi
BASE_URL="http://127.0.0.1:${PORT}"

echo "[verify] starting HTTP server on $BASE_URL ..."
"$BIN" serve --port "$PORT" --web "$ROOT/web" --state "$STATE_FILE" \
  >"$SERVER_LOG" 2>&1 &
SERVER_PID=$!

cleanup() {
  if kill -0 "$SERVER_PID" >/dev/null 2>&1; then
    kill "$SERVER_PID" >/dev/null 2>&1 || true
    wait "$SERVER_PID" >/dev/null 2>&1 || true
  fi
}
trap cleanup EXIT INT TERM

# The Python checker waits for /api/health itself.
python3 -I "$ROOT/scripts/http_sequence_check.py" \
  --base-url "$BASE_URL" \
  --output-dir "$OUTPUT_DIR" | tee "$OUTPUT_DIR/http-check-console.txt"

if ps -p "$SERVER_PID" >/dev/null 2>&1; then
  ps -o pid=,rss=,vsz=,comm= -p "$SERVER_PID" | awk '{printf "pid=%s rss_kib=%s vsz_kib=%s comm=%s\n",$1,$2,$3,$4}' \
    > "$OUTPUT_DIR/server-memory.txt" || true
fi

echo "[verify] evidence:"
find "$OUTPUT_DIR" -maxdepth 1 -type f -printf '%f %s bytes\n' | sort
echo "[verify] DONE"
