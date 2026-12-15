# Installation Guide / 安装说明

`bazel-deps-checker` is a local C++17 tool for inspecting Bazel dependency graphs,
unused dependencies, cycles, and build-time profiles.

The primary supported environment is Ubuntu 22.04. macOS is also usable for local
development when the same toolchain dependencies are available.

## Requirements / 环境依赖

- C++17 compiler:
  - Ubuntu: `clang++` or `g++`
  - macOS: Apple Clang from Xcode Command Line Tools
- Bazel or Bazelisk for real workspace analysis
- Python 3 for benchmark summarization scripts
- `curl` for Web UI smoke checks and cache benchmarks
- Bash-compatible shell

Ubuntu example:

```bash
sudo apt-get update
sudo apt-get install -y clang python3 curl
```

macOS example:

```bash
xcode-select --install
brew install bazelisk python
```

If Bazel is not installed, graph/source/parser synthetic micro-benchmarks can
still run, but real workspace analysis and cache/Web UI benchmark runs require
`bazel` or `bazelisk`.

## Build / 编译

The most direct local build path uses the same C++17 command as the validation
scripts:

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic \
  -Isrc -Isrc/common -Isrc/core -Isrc/runtime -Ithirds \
  $(find src -name '*.cpp' | tr '\n' ' ') \
  -o /tmp/bazel-deps-analyzer
```

Run the CLI help:

```bash
/tmp/bazel-deps-analyzer --help
```

If Bazel is available, the project also defines a Bazel binary:

```bash
bazel build //:bazel-deps-analyzer
bazel-bin/bazel-deps-analyzer --help
```

If Bazel build fails because Bazel or module dependencies are unavailable, use
the direct `clang++` build above as the fallback.

## Run / 运行

Analyze a Bazel workspace:

```bash
/tmp/bazel-deps-analyzer -w /path/to/workspace
/tmp/bazel-deps-analyzer -w /path/to/workspace --unused -f json -o unused.json
/tmp/bazel-deps-analyzer -w /path/to/workspace --target //src/... --unused
```

Start the local Web UI:

```bash
/tmp/bazel-deps-analyzer --ui --port 8080
```

Health check:

```bash
curl -fsS http://127.0.0.1:8080/api/health
```

## Validation / 验证

Run the unit test suite:

```bash
bash tests/run_tests.sh
```

Run the Web UI smoke test:

```bash
bash scripts/smoke_ui.sh
```

Run low-sample benchmark checks:

```bash
SAMPLES=2 bash scripts/benchmark_parser.sh
SAMPLES=2 bash scripts/benchmark_graph.sh
SAMPLES=2 bash scripts/benchmark_source_analyzer.sh
SAMPLES=2 bash scripts/benchmark_all.sh
```

The cache/Web UI benchmark uses a real Bazel workspace. If Bazel is not found,
`benchmark_all.sh` skips that portion by default and still runs the synthetic
parser, graph, and source-analysis benchmarks.

## Common Issues / 常见问题

- `Bazel binary 'bazel' not found in PATH`
  - Install Bazel/Bazelisk or pass `--bazel_path /absolute/path/to/bazel`.
- `The specified path is not a valid Bazel workspace`
  - Use a directory containing `MODULE.bazel`, `WORKSPACE`, or `WORKSPACE.bazel`.
- Web UI starts but analysis fails
  - Open `/api/health`, then use the UI preflight panel to check workspace and
    Bazel configuration.
- Benchmark numbers vary between runs
  - Use `SAMPLES=6 WARMUP_SAMPLES=1` and compare median or post-warmup median.
- Cache benchmark fails without Bazel
  - This is expected. Install Bazel/Bazelisk or set `RUN_CACHE_BENCHMARK=0` when
    using `scripts/benchmark_all.sh`.
