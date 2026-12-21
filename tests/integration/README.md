# Integration validation

These suites are opt-in and are separate from the default unit-test entry point. They use only Python's standard library and local processes.

## WebServer lifecycle (no Bazel required)

Prerequisites: POSIX signals, Python 3, and a compiled analyzer. `fake_bazel.py` supplies deterministic query results and a controllable delay; no real Bazel installation or network access is used.

From the repository root:

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -pthread \
  -Isrc -Isrc/common -Isrc/core -Isrc/runtime -Ithirds \
  $(find src -name '*.cpp') -o /tmp/bazel-deps-analyzer

python3 tests/integration/web_server_lifecycle.py /tmp/bazel-deps-analyzer
# Equivalent binary selection:
ANALYZER_BINARY=/tmp/bazel-deps-analyzer python3 tests/integration/web_server_lifecycle.py
```

The default is three rounds. Each round checks health, wakes a client blocked in an incomplete HTTP request during SIGTERM, requires exit within 5 seconds, and separately verifies that analyses running at SIGTERM finish naturally and queued tasks reach terminal states. `LIFECYCLE_ROUNDS=1` or `--rounds 1` shortens local debugging; `--fake-delay` controls each fake Bazel invocation.

Exit 0 means every scenario passed. Exit 1 reports the failed assertion and server log excerpt. The pre-bounded-lifecycle implementation is expected to fail the incomplete-client check because its old shutdown wait is about 10 seconds. Every scenario uses isolated `HOME`/`TMPDIR` directories and cleans its process group, sockets, logs, and temporary workspace on failure.

## Real Bazel CLI and Web API

Prerequisites: Python 3, a C++17 compiler when no prebuilt analyzer is supplied, and a working Bazel/Bazelisk compatible with native C++ rules. Select Bazel with `BAZEL=/path/to/bazel`, or put `bazel`/`bazelisk` on `PATH`.

```bash
# Compile automatically, then run all real-Bazel scenarios:
bash tests/integration/run_bazel_integration.sh

# Reuse a binary:
ANALYZER_BINARY=/tmp/bazel-deps-analyzer bash tests/integration/run_bazel_integration.sh
BAZEL=/opt/bazel/bin/bazel ANALYZER_BINARY=/tmp/bazel-deps-analyzer \
  bash tests/integration/run_bazel_integration.sh
```

The runner copies `fixtures/` to a temporary directory and never edits the checked-in fixture. The fixture has no external repositories. Assertions cover a known `//cycle:a`/`//cycle:b` cycle, a known unused dependency, build-time analysis of `//app:app`, `--tests`, `--exclude`, and one Web API submit/poll/full-result/SIGTERM flow. Polling and process deadlines are deliberately generous.

Exit 0 means all real-Bazel scenarios passed. Missing Bazel, a non-executable `BAZEL`, failed analysis, invalid JSON, or a lifecycle assertion exits nonzero with an actionable message. There is no silent skip when Bazel is unavailable.

## Default tests

`tests/run_tests.sh` remains the default unit-test suite. It does not invoke these integration scripts and does not require Bazel. Run these integration commands explicitly when their additional lifecycle or real-Bazel coverage is wanted.
