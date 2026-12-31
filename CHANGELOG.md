# Changelog

## Unreleased

### Review findings fixes (2026-12-16)

- Restored a clean full build by fixing `WebServer` compile errors and wiring `SourceAnalyzer` stats (including `removable_scan_ms`) into SDK performance reports
- Fixed `BuildTimeAnalyzer` deadlock when reloading an existing profile and corrected memory event unit parsing (`10 MB` etc.)
- Restored the Web UI recent-task panel (`task-history-panel`) and workspace action styles; fixed `OutputReport` longest-cycle calculation, JSON control-character escaping, TTY detection, and unsupported format validation
- Fixed cycle path duplication, self-loop reporting as `DIRECT_CYCLE`, dependency layer ordering, and removable-dependency confidence handling
- Unified workspace fingerprinting (build files always, sources when needed), invalidated Web/context caches correctly, and detected non-zero Bazel exit codes with fallback
- Treated Bazel query exit code 3 (`--keep_going` partial success) as usable partial results, avoided caching failed parses, and switched fingerprint paths to lexically-relative traversal with shared watch-file rules
- Wired `--tests`, `--exclude`, `--log-level`, `--quiet`, and `--retry-count` through CLI/parser/SDK; removed unimplemented `--max-depth` and `--cache-dir`
- Hardened shell execution with `ShellQuote`, strict `--target` validation, no global cwd mutation, and removed wildcard CORS headers
- Protected all `CycleDetector` edge caches and joined background Web UI task threads on shutdown
- Fixed benchmark/smoke script include paths to resolve from the repository root; added homepage `task-history-panel` check to `smoke_ui.sh`
- Extended the existing embedded GoogleTest unit test suite (`tests/run_tests.sh`) and synced README / PROGRESS documentation

### Core stabilization (2026-12-31)

- Replaced per-request analysis threads with a bounded `AnalysisTaskExecutor` (2 workers, 32 queued tasks); queue-full and shutting-down requests return `503` with stable error codes
- Replaced the unsafe 10-second client shutdown timeout with tracked client sockets and condition-variable draining; SIGTERM now wakes blocked clients and waits for all handlers before destroying server state
- Ignored `SIGPIPE` so writing to a disconnected client cannot terminate the server
- Added deterministic executor unit tests, WebServer lifecycle integration tests, and an opt-in real-Bazel CLI/Web integration suite with local-only fixtures

### CLI and output unification

- Reworked command-line parsing to use explicit value-based parsing instead of global singleton access
- Unified help / error handling at the entry layer
- Standardized output behavior for `cycle`, `unused`, and `build-time`
- Added shared output-file / output-format semantics for build-time analysis

### Web UI productization

- Added a local interactive Web UI with async background task execution
- Added recent task history with persisted task metadata
- Added task filtering, paging, reopen, rerun, and config reapply flows
- Added recent workspaces, favorite workspaces, and remembered UI preferences
- Added analysis presets with one-click run and apply actions
- Added task detail drawer with mode-specific result summaries
- Added compare view for current result vs baseline task
- Added in-drawer trend comparison against the latest comparable successful task
- Added task snapshot export as JSON / Markdown
- Added clipboard copy for task summaries

### Performance

- Added response-cache reuse for repeated UI requests
- Added cross-mode warm-up for `cycle` and `unused`
- Added workspace dependency-context reuse
- Added parser workspace cache invalidation based on key Bazel files
- Optimized dependency graph traversal, cycle detection, and source-analysis caches
- Updated benchmark workflow to use repeated samples with median / mean reporting

### Documentation

- Expanded README with productized Web UI behavior and workflow guidance
- Added task drawer, presets, compare, snapshot, and FAQ documentation
- Added `PERF_NOTES.md` for performance-layer explanation
- Added `ROADMAP.md` for product priorities and non-goals

### Validation

- Repeatedly validated with full `clang++ -std=c++17 ...` builds
- Verified local Web UI startup and smoke-checked key user-facing flows
- Unit test suite (`bash tests/run_tests.sh`) passes 241/241 tests (0 failed)
- Web UI homepage smoke check confirms `/api/health` and `task-history-panel` rendering
