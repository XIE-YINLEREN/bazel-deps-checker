#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FIXTURE_DIR="$ROOT_DIR/tests/integration/fixtures"

fail() {
  printf 'ERROR: %s\n' "$*" >&2
  exit 1
}

if [[ -n "${BAZEL:-}" ]]; then
  BAZEL_BIN="$BAZEL"
elif command -v bazel >/dev/null 2>&1; then
  BAZEL_BIN="$(command -v bazel)"
elif command -v bazelisk >/dev/null 2>&1; then
  BAZEL_BIN="$(command -v bazelisk)"
else
  fail "real Bazel integration requires BAZEL=/path/to/bazel or bazel/bazelisk on PATH. Install Bazel, then rerun; this suite never silently skips."
fi

if [[ "$BAZEL_BIN" == */* ]]; then
  [[ -x "$BAZEL_BIN" ]] || fail "BAZEL is not executable: $BAZEL_BIN"
else
  BAZEL_BIN="$(command -v "$BAZEL_BIN")" || fail "Bazel command not found on PATH: $BAZEL_BIN"
fi
command -v python3 >/dev/null 2>&1 || fail "python3 is required for JSON assertions and process cleanup"
[[ -d "$FIXTURE_DIR" ]] || fail "checked-in fixture is missing: $FIXTURE_DIR"

TEMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/bazel-deps-real-integration.XXXXXX")"
cleanup() {
  rm -rf "$TEMP_ROOT"
}
trap cleanup EXIT HUP INT TERM

ANALYZER_BIN="${ANALYZER_BINARY:-${1:-}}"
if [[ -z "$ANALYZER_BIN" ]]; then
  CXX_BIN="${CXX:-clang++}"
  command -v "$CXX_BIN" >/dev/null 2>&1 || fail "C++ compiler not found: $CXX_BIN (set CXX or provide ANALYZER_BINARY)"
  ANALYZER_BIN="$TEMP_ROOT/bazel-deps-analyzer"
  SOURCES=()
  while IFS= read -r -d '' source_file; do
    SOURCES+=("$source_file")
  done < <(find "$ROOT_DIR/src" -name '*.cpp' -print0)
  printf 'Compiling analyzer with %s...\n' "$CXX_BIN"
  "$CXX_BIN" -std=c++17 -Wall -Wextra -Wpedantic -pthread \
    -I"$ROOT_DIR/src" -I"$ROOT_DIR/src/common" -I"$ROOT_DIR/src/core" \
    -I"$ROOT_DIR/src/runtime" -I"$ROOT_DIR/thirds" \
    "${SOURCES[@]}" -o "$ANALYZER_BIN"
else
  [[ -x "$ANALYZER_BIN" ]] || fail "analyzer is not executable: $ANALYZER_BIN"
  ANALYZER_BIN="$(cd "$(dirname "$ANALYZER_BIN")" && pwd)/$(basename "$ANALYZER_BIN")"
fi

WORKSPACE_DIR="$TEMP_ROOT/workspace"
mkdir -p "$WORKSPACE_DIR" "$TEMP_ROOT/home" "$TEMP_ROOT/tmp" "$TEMP_ROOT/reports"
cp -R "$FIXTURE_DIR/." "$WORKSPACE_DIR/"

export HOME="$TEMP_ROOT/home"
export TMPDIR="$TEMP_ROOT/tmp"

printf 'Using real Bazel: %s\n' "$BAZEL_BIN"
printf 'Copied fixture: %s\n' "$WORKSPACE_DIR"
python3 "$ROOT_DIR/tests/integration/real_bazel_integration.py" \
  --analyzer "$ANALYZER_BIN" \
  --bazel "$BAZEL_BIN" \
  --workspace "$WORKSPACE_DIR"
