#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RESULTS_DIR="${RESULTS_DIR:-/tmp/bazel-deps-checker-benchmarks}"
BUILD_OUTPUT="${BUILD_OUTPUT:-${RESULTS_DIR}/bazel-deps-graph-benchmark}"
SAMPLES="${SAMPLES:-3}"
WARMUP_SAMPLES="${WARMUP_SAMPLES:-0}"
RESULTS_FILE="${RESULTS_FILE:-${RESULTS_DIR}/graph-results.txt}"

mkdir -p "$RESULTS_DIR"

echo "[1/3] Compiling graph micro-benchmark..."
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic \
  -I"$ROOT_DIR/src" -I"$ROOT_DIR/src/common" -I"$ROOT_DIR/src/core" \
  -I"$ROOT_DIR/src/runtime" -I"$ROOT_DIR/thirds" \
  "$ROOT_DIR/scripts/graph_micro_benchmark.cpp" \
  "$ROOT_DIR/scripts/graph_benchmark_source_analyzer_stub.cpp" \
  "$ROOT_DIR/src/common/log/logger.cpp" \
  "$ROOT_DIR/src/core/graph/DependencyGraph.cpp" \
  -o "$BUILD_OUTPUT"

: > "$RESULTS_FILE"

echo "[2/3] Running benchmark (${SAMPLES} samples)..."
for sample in $(seq 1 "$SAMPLES"); do
  echo "  - sample ${sample}/${SAMPLES}"
  {
    echo "=== SAMPLE ${sample} ==="
    "$BUILD_OUTPUT"
    echo
  } >> "$RESULTS_FILE"
done

echo "[3/3] Summarizing results..."
SUMMARY_ARGS=("$RESULTS_FILE" "$WARMUP_SAMPLES")
if [[ "${FAIL_ON_REGRESSION:-0}" == "1" ]]; then
  SUMMARY_ARGS+=("--fail-on-regression")
fi
python3 "$ROOT_DIR/scripts/summarize_benchmark.py" "${SUMMARY_ARGS[@]}"

echo
echo "Raw sample output saved to: $RESULTS_FILE"
