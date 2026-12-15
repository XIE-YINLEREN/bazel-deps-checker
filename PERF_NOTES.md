# Performance Notes

## Overview

This project now has several optimization layers across CLI execution, Web UI task orchestration,
dependency graph analysis, and source-level include analysis.

The goal of this note is to make future performance work easier to reason about and easier to
measure consistently.

## Current Fast Paths

- **Web response cache**
  - Keyed by `workspace + bazel + mode + include_tests`
  - Used by `/api/analyze`
  - Cache hits can return immediately without background task creation

- **Cross-mode warm-up**
  - Running `cycle` or `unused` computes both reports together
  - Warm `unused` after `cycle` should usually be much faster than a cold run

- **Workspace dependency-context cache**
  - Reuses parsed Bazel targets, `DependencyGraph`, and `CycleDetector`
  - Invalidated by workspace fingerprint changes

- **Parser workspace cache**
  - Reuses parsed Bazel query results
  - Invalidated by `WORKSPACE` / `WORKSPACE.bazel` / `MODULE.bazel` / `BUILD*`

- **DependencyGraph optimizations**
  - Reverse dependency cache
  - Transitive dependency cache
  - Direct edge adjacency set
  - Internal node-id indexing for transitive traversal
  - SCC prefiltering before cycle DFS
  - Small-SCC fast path for self-cycle and 2-node cycle cases

- **CycleDetector optimizations**
  - Cached cycle analysis results
  - Cached unused dependency results
  - Cached edge-level code analysis
  - Cached edge-level target analysis
  - Cached critical dependency checks

- **SourceAnalyzer optimizations**
  - Parsed include cache per file
  - Recursive header include closure cache
  - Dependency-needed cache per `target -> dependency`
  - Removable dependencies cache per target
  - Reverse index: `provided_header -> targets`
  - Reduced retained `TargetAnalysis` payload to only query-relevant sets

- **Task persistence optimizations**
  - Task index and full task results are stored separately
  - `/api/tasks/<task_id>` returns lightweight metadata by default
  - Full result is only loaded on demand with `?include_result=1`

## Measurement Guidance

Use benchmark scripts instead of single manual runs. For a full local pass:

```bash
SAMPLES=3 bash scripts/benchmark_all.sh
```

The combined runner writes raw logs and a compact summary under
`/tmp/bazel-deps-checker-benchmarks` by default. Override with `RESULTS_DIR`.

### Benchmark Matrix

| Script | Measures | Requires Bazel | Default output |
| --- | --- | --- | --- |
| `scripts/benchmark_parser.sh` | parser label/deps handling, or real parser cache path | optional | `${RESULTS_DIR}/parser-results.txt` |
| `scripts/benchmark_graph.sh` | graph construction, cycles, unused scan, reachability | no | `${RESULTS_DIR}/graph-results.txt` |
| `scripts/benchmark_source_analyzer.sh` | cold source analysis and warm dependency checks | no | `${RESULTS_DIR}/source-analyzer-results.txt` |
| `scripts/benchmark_cache.sh` | Web UI cold cycle and warm unused end-to-end paths | yes | `${RESULTS_DIR}/cache-summary.txt` |
| `scripts/benchmark_all.sh` | all available benchmark groups | cache portion only | `${RESULTS_DIR}/benchmark-all-summary.txt` |

For end-to-end cache behavior:

```bash
SAMPLES=3 bash scripts/benchmark_cache.sh
```

For parser work:

```bash
SAMPLES=3 bash scripts/benchmark_parser.sh
```

`benchmark_parser.sh` checks `WORKSPACE_PATH` and `BAZEL_BINARY`. If both point
to a usable Bazel workspace, it measures `AdvancedBazelQueryParser::ParseWorkspace`
and the parser cache hit path. Otherwise it uses synthetic label/dependency data
so parser hot spots remain measurable without Bazel.

For graph-only work that should be measurable without Bazel, use the micro-benchmark:

```bash
SAMPLES=3 bash scripts/benchmark_graph.sh
```

For source-analysis work, use the dedicated SourceAnalyzer benchmark:

```bash
SAMPLES=3 bash scripts/benchmark_source_analyzer.sh
```

Optional knobs:

```bash
NODES=5000 FANOUT=8 CYCLE_SPAN=13 QUERY_ROUNDS=30 SAMPLES=5 bash scripts/benchmark_graph.sh
TARGETS=200 DEPS_PER_TARGET=8 SOURCES_PER_TARGET=4 SAMPLES=5 bash scripts/benchmark_source_analyzer.sh
WARMUP_SAMPLES=1 SAMPLES=6 bash scripts/benchmark_graph.sh
WARMUP_SAMPLES=1 SAMPLES=6 bash scripts/benchmark_source_analyzer.sh
RESULTS_DIR=/tmp/my-bench SAMPLES=3 bash scripts/benchmark_all.sh
```

All benchmark summaries include:

- per-sample values
- sample count
- median
- mean
- min / max
- p90
- optional post-warmup median / mean / p90 when `WARMUP_SAMPLES` is set

`scripts/summarize_benchmark.py` also accepts optional thresholds:

```bash
python3 scripts/summarize_benchmark.py /tmp/results.txt 1 \
  --threshold "Build graph=4.0" \
  --fail-on-regression
```

Thresholds compare against the post-warmup median when warmup samples are
provided, otherwise against the regular median. `FAIL_ON_REGRESSION=1` forwards
the fail-on-regression flag from benchmark shell scripts.

The cache benchmark:

- compiles the binary
- starts the Web UI locally
- clears caches before each sample
- measures `cold cycle`
- measures `warm unused` after a `cycle` warm-up
- reports per-sample timings
- reports median and mean

The graph micro-benchmark:

- compiles a small standalone benchmark driver
- generates a synthetic dependency graph in memory
- measures graph construction, cycle detection, unused-dependency scan, and reachability checks
- reports per-sample timings plus median/mean summaries
- can optionally report post-warmup summaries after dropping the first N samples
- avoids Bazel and Web UI overhead so graph-only regressions are easier to spot

The SourceAnalyzer micro-benchmark:

- generates a synthetic temporary workspace with headers and sources
- measures cold target analysis plus warm dependency/removable-dependency queries
- exposes synthetic-workspace knobs so include/dependency density can be scaled up
- reports per-sample timings plus median/mean summaries
- can optionally report post-warmup summaries after dropping the first N samples

The parser micro-benchmark:

- compiles a small standalone benchmark driver
- uses the real Bazel parser/cache path when `WORKSPACE_PATH` is a Bazel workspace
  and `BAZEL_BINARY` is executable
- falls back to synthetic `label_kind` and dependency outputs when Bazel is not available
- measures line splitting, label parsing, dependency extraction, and label-to-path conversion

Median is the preferred comparison number for local development.

## Current Local Baseline

These reference numbers were captured locally on **2026-03-28** with:

```bash
SAMPLES=5 bash scripts/benchmark_graph.sh
SAMPLES=5 bash scripts/benchmark_source_analyzer.sh
```

Treat them as a regression-detection baseline for this repository state, not as absolute targets
across different machines.

When first-sample noise matters, prefer a post-warmup baseline such as:

```bash
SAMPLES=6 WARMUP_SAMPLES=1 bash scripts/benchmark_graph.sh
SAMPLES=6 WARMUP_SAMPLES=1 bash scripts/benchmark_source_analyzer.sh
```

### Graph micro-benchmark

- `Build graph`
  - median: `2.798 ms`
  - mean: `3.544 ms`
- `Find cycles`
  - median: `1.769 ms`
  - mean: `1.833 ms`
- `Unused scan`
  - median: `0.105 ms`
  - mean: `0.103 ms`
- `Reachability batch`
  - median: `1.249 ms`
  - mean: `1.254 ms`

### SourceAnalyzer micro-benchmark

- `Cold analyze batch`
  - median: `86.248 ms`
  - mean: `86.297 ms`
- `Warm dependency checks`
  - median: `0.049 ms`
  - mean: `0.049 ms`
- `Warm removable scan`
  - median: `0.006 ms`
  - mean: `0.006 ms`
- `Stats parse_file_ms`
  - median: `8.532 ms`
  - mean: `8.500 ms`
- `Stats analyze_target_ms`
  - median: `76.065 ms`
  - mean: `76.031 ms`
- `Stats dependency_check_ms`
  - median: `0.194 ms`
  - mean: `0.195 ms`

### Post-warmup local baseline

These post-warmup reference numbers were captured locally on **2026-03-28** with:

```bash
SAMPLES=6 WARMUP_SAMPLES=1 bash scripts/benchmark_graph.sh
SAMPLES=6 WARMUP_SAMPLES=1 bash scripts/benchmark_source_analyzer.sh
```

They are useful when the first sample is measurably slower due to one-time setup effects.

#### Graph micro-benchmark

- `Build graph`
  - post-warmup median: `2.794 ms`
  - post-warmup mean: `2.765 ms`
- `Find cycles`
  - post-warmup median: `1.747 ms`
  - post-warmup mean: `1.746 ms`
- `Unused scan`
  - post-warmup median: `0.099 ms`
  - post-warmup mean: `0.101 ms`
- `Reachability batch`
  - post-warmup median: `1.227 ms`
  - post-warmup mean: `1.227 ms`

#### SourceAnalyzer micro-benchmark

- `Cold analyze batch`
  - post-warmup median: `86.292 ms`
  - post-warmup mean: `86.251 ms`
- `Warm dependency checks`
  - post-warmup median: `0.050 ms`
  - post-warmup mean: `0.051 ms`
- `Warm removable scan`
  - post-warmup median: `0.006 ms`
  - post-warmup mean: `0.006 ms`
- `Stats parse_file_ms`
  - post-warmup median: `8.555 ms`
  - post-warmup mean: `8.601 ms`
- `Stats analyze_target_ms`
  - post-warmup median: `76.296 ms`
  - post-warmup mean: `76.719 ms`
- `Stats dependency_check_ms`
  - post-warmup median: `0.208 ms`
  - post-warmup mean: `0.211 ms`

## Interpreting Results

- **Cold cycle**
  - Includes Bazel-side setup, parsing, graph prep, and report generation
  - Usually dominated by dependency preparation and external process cost

- **Warm unused**
  - Mostly reflects cache effectiveness and residual analysis overhead
  - Useful for validating graph/source-analysis optimizations

- **Parser synthetic**
  - Does not measure Bazel process startup or query time
  - Useful for parser string-processing regressions on machines without Bazel

- **Parser real-bazel**
  - Includes Bazel query, workspace fingerprinting, and parser cache behavior
  - Prefer this mode before changing query shape or cache invalidation

If `warm unused` regresses a little but `cold cycle` improves, the change may still be valuable.
If both regress, inspect the latest cache-related or graph-analysis changes first.

## Known Bottlenecks

- Bazel invocation / dependency preparation still dominates cold path latency
- First-time `SourceAnalyzer::AnalyzeTarget()` remains more expensive than later cached lookups
- End-to-end timings on small workspaces can be noisy; differences below ~10–20 ms should be treated cautiously

## Regression Guidance

- Prefer median for day-to-day comparisons.
- Use `SAMPLES=6 WARMUP_SAMPLES=1` when first-sample noise is visible.
- Treat changes under 10% as noise unless they reproduce across repeated runs.
- For script-level gates, start with generous thresholds and only enable
  `FAIL_ON_REGRESSION=1` once a baseline is stable on the same machine.
- Cache/Web UI benchmark failures without Bazel are expected; use
  `RUN_CACHE_BENCHMARK=0 bash scripts/benchmark_all.sh` to skip explicitly.

## Recommended Next Steps

Highest-value next investigations:

1. Further reduce first-time `SourceAnalyzer` target analysis cost
2. Move more cycle enumeration internals onto node-id structures
3. Add CI-facing benchmark thresholds once local baselines are stable
