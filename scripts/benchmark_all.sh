#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RESULTS_DIR="${RESULTS_DIR:-/tmp/bazel-deps-checker-benchmarks}"
SAMPLES="${SAMPLES:-3}"
WARMUP_SAMPLES="${WARMUP_SAMPLES:-0}"
SUMMARY_FILE="${SUMMARY_FILE:-${RESULTS_DIR}/benchmark-all-summary.txt}"
RUN_CACHE_BENCHMARK="${RUN_CACHE_BENCHMARK:-auto}"

mkdir -p "$RESULTS_DIR"

run_and_capture() {
  local label="$1"
  local script_path="$2"
  local log_path="$3"

  echo "== ${label} =="
  if SAMPLES="$SAMPLES" WARMUP_SAMPLES="$WARMUP_SAMPLES" RESULTS_DIR="$RESULTS_DIR" bash "$script_path" | tee "$log_path"; then
    echo "== ${label}: completed =="
    return 0
  fi

  echo "== ${label}: failed =="
  return 1
}

append_metric_summary() {
  local label="$1"
  local log_path="$2"

  {
    echo "## ${label}"
    awk '
      /^[^[:space:]].*:$/ { metric=$0; sub(/:$/, "", metric) }
      /^[[:space:]]+median:/ { median=$2 }
      /^[[:space:]]+mean:/ { mean=$2 }
      /^[[:space:]]+p90:/ {
        p90=$2
        if (metric != "") {
          printf("- %s: median=%s ms, mean=%s ms, p90=%s ms\n", metric, median, mean, p90)
        }
      }
    ' "$log_path"
    echo
  } >> "$SUMMARY_FILE"
}

should_run_cache() {
  if [[ "$RUN_CACHE_BENCHMARK" == "1" || "$RUN_CACHE_BENCHMARK" == "true" ]]; then
    return 0
  fi
  if [[ "$RUN_CACHE_BENCHMARK" == "0" || "$RUN_CACHE_BENCHMARK" == "false" ]]; then
    return 1
  fi

  if command -v bazel >/dev/null 2>&1 || command -v bazelisk >/dev/null 2>&1; then
    return 0
  fi
  return 1
}

: > "$SUMMARY_FILE"
{
  echo "# bazel-deps-checker benchmark summary"
  echo
  echo "- results_dir: ${RESULTS_DIR}"
  echo "- samples: ${SAMPLES}"
  echo "- warmup_samples: ${WARMUP_SAMPLES}"
  echo
} >> "$SUMMARY_FILE"

PARSER_LOG="${RESULTS_DIR}/parser-summary.log"
GRAPH_LOG="${RESULTS_DIR}/graph-summary.log"
SOURCE_LOG="${RESULTS_DIR}/source-analyzer-summary.log"
CACHE_LOG="${RESULTS_DIR}/cache-summary.log"

run_and_capture "Parser" "$ROOT_DIR/scripts/benchmark_parser.sh" "$PARSER_LOG"
append_metric_summary "Parser" "$PARSER_LOG"

run_and_capture "Graph" "$ROOT_DIR/scripts/benchmark_graph.sh" "$GRAPH_LOG"
append_metric_summary "Graph" "$GRAPH_LOG"

run_and_capture "SourceAnalyzer" "$ROOT_DIR/scripts/benchmark_source_analyzer.sh" "$SOURCE_LOG"
append_metric_summary "SourceAnalyzer" "$SOURCE_LOG"

if should_run_cache; then
  if run_and_capture "Cache/Web UI" "$ROOT_DIR/scripts/benchmark_cache.sh" "$CACHE_LOG"; then
    {
      echo "## Cache/Web UI"
      sed -n 's/.*median: /- /p; s/Warm\\/Cold ratio: /- Warm\\/Cold ratio: /p' "$CACHE_LOG"
      echo
    } >> "$SUMMARY_FILE"
  else
    {
      echo "## Cache/Web UI"
      echo "- skipped: cache benchmark failed; inspect ${CACHE_LOG}"
      echo
    } >> "$SUMMARY_FILE"
  fi
else
  echo "== Cache/Web UI: skipped, Bazel not found =="
  {
    echo "## Cache/Web UI"
    echo "- skipped: Bazel was not found; set RUN_CACHE_BENCHMARK=1 after installing Bazel/Bazelisk."
    echo
  } >> "$SUMMARY_FILE"
fi

echo
echo "Combined benchmark summary saved to: $SUMMARY_FILE"
