#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-/tmp/bazel-deps-tests}"
TEST_BINARY="${BUILD_DIR}/run_tests"

SRCS=(
    "$ROOT_DIR/tests/sanity_test.cpp"
    "$ROOT_DIR/tests/dependency_graph_test.cpp"
    "$ROOT_DIR/tests/source_analyzer_test.cpp"
    "$ROOT_DIR/tests/cycle_detector_test.cpp"
    "$ROOT_DIR/tests/output_report_test.cpp"
    "$ROOT_DIR/tests/command_line_test.cpp"
    "$ROOT_DIR/tests/build_time_analyzer_test.cpp"
    "$ROOT_DIR/tests/web_ui_page_test.cpp"
    "$ROOT_DIR/tests/parser_test.cpp"
    "$ROOT_DIR/tests/workspace_fingerprint_test.cpp"
    "$ROOT_DIR/tests/shell_quote_test.cpp"
    "$ROOT_DIR/tests/analysis_task_executor_test.cpp"
)

LIB_SRCS=(
    "$ROOT_DIR/src/common/cli/CommandLine.cpp"
    "$ROOT_DIR/src/common/WorkspaceFingerprint.cpp"
    "$ROOT_DIR/src/common/log/logger.cpp"
    "$ROOT_DIR/src/core/analysis/SourceAnalyzer.cpp"
    "$ROOT_DIR/src/core/graph/DependencyGraph.cpp"
    "$ROOT_DIR/src/core/analysis/CycleDetector.cpp"
    "$ROOT_DIR/src/core/output/OutputReport.cpp"
    "$ROOT_DIR/src/core/parser/AdvancedBazelQueryParser.cpp"
    "$ROOT_DIR/src/core/analysis/BuildTimeAnalyzer.cpp"
    "$ROOT_DIR/src/runtime/BazelAnalyzerSDK.cpp"
    "$ROOT_DIR/src/runtime/AnalysisTaskExecutor.cpp"
    "$ROOT_DIR/src/runtime/WebServer.cpp"
    "$ROOT_DIR/src/runtime/WebUiPage.cpp"
    "$ROOT_DIR/thirds/googletest/gtest-all.cc"
    "$ROOT_DIR/thirds/googletest/gtest_main.cc"
)

# Only compile test files that exist
EXISTING_SRCS=()
for src in "${SRCS[@]}"; do
    if [[ -f "$src" ]]; then
        EXISTING_SRCS+=("$src")
    fi
done

if [[ ${#EXISTING_SRCS[@]} -eq 0 ]]; then
    echo "ERROR: No test files found."
    exit 1
fi

mkdir -p "$BUILD_DIR"

echo "[1/3] Compiling tests (${#EXISTING_SRCS[@]} test files)..."
clang++ -std=c++17 -O0 -g -Wall -Wextra -pthread \
    -I"$ROOT_DIR/src" \
    -I"$ROOT_DIR/src/common" \
    -I"$ROOT_DIR/src/core" \
    -I"$ROOT_DIR/src/runtime" \
    -I"$ROOT_DIR/thirds" \
    -I"$ROOT_DIR/thirds/googletest/include" \
    -I"$ROOT_DIR/thirds/googletest" \
    -DGTEST_HAS_PTHREAD=0 \
    "${EXISTING_SRCS[@]}" \
    "${LIB_SRCS[@]}" \
    -o "$TEST_BINARY"

echo "[2/3] Running tests..."
"$TEST_BINARY" --gtest_color=yes "$@"

echo "[3/3] All tests passed."
