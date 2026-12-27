#!/usr/bin/env bash
# Unified multi-language coverage runner across C++ (gcov), Python (coverage.py),
# TypeScript/Node.js (Node V8 coverage), and Browser/WASM JS (Playwright Chromium V8).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORKSPACE=$(cd "$ROOT/.." && pwd)
BUILD_DIR=${1:-"$WORKSPACE/.r74/cpp-coverage"}
if [ "$#" -ge 1 ]; then shift; fi
MCP_DIR=${BESPRITED_MCP_DIR:-"$WORKSPACE/besprited-mcp"}
WEB_DIR=${BESPRITED_DIR:-"$WORKSPACE/.r74/v072/build/web/bin"}
ASEPRITE_BIN=${ASEPRITE:-"$HOME/.local/bin/aseprite"}

echo "======================================================================"
echo "1/3  C++ (gcov) + Python (coverage.py) + 20/20 Aseprite CLI parity"
echo "======================================================================"
ASEPRITE="$ASEPRITE_BIN" bash "$ROOT/tools/run_coverage.sh" "$BUILD_DIR" "$@"

if [ -d "$MCP_DIR" ] && command -v node >/dev/null; then
  echo ""
  echo "======================================================================"
  echo "2/3  TypeScript / Node.js V8 Integration Coverage (besprited-mcp)"
  echo "======================================================================"
  (
    cd "$MCP_DIR"
    BESPRITED_ROOT="$ROOT" \
    BESPRITED_WORKER="$BUILD_DIR/bin/besprited-document-server" \
    BESPRITED_DIR="$WEB_DIR" \
    ASEPRITE="$ASEPRITE_BIN" \
    npm run test:coverage:full
  )

  if [ -f "$WEB_DIR/besprited.wasm" ]; then
    echo ""
    echo "======================================================================"
    echo "3/3  Browser / WASM JS Chromium V8 Coverage (Playwright CDP)"
    echo "======================================================================"
    (
      cd "$MCP_DIR"
      BESPRITED_ROOT="$ROOT" \
      BESPRITED_WORKER="$BUILD_DIR/bin/besprited-document-server" \
      BESPRITED_DIR="$WEB_DIR" \
      npm run test:coverage:browser
    )
  fi
fi
