#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_BIN="${SCRIPT_DIR}/htpgsata"

clang++ -std=c++17 -O2 -Wall -Wextra \
  -framework IOKit -framework CoreFoundation \
  "${SCRIPT_DIR}/htpgsata.cpp" \
  -o "${OUT_BIN}"

echo "Built: ${OUT_BIN}"
