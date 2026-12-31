# bazel-deps-checker

> 分析 Bazel C++ 依赖：检查未使用依赖、循环依赖与构建耗时，支持 CLI 报告和本地 Web UI。  
> Analyze Bazel C++ dependencies: unused deps, cycles, and build time, with CLI reports and a local Web UI.

开发中；主要在 Ubuntu 22.04 与 macOS 上验证。  
Work in progress; primarily validated on Ubuntu 22.04 and macOS.

| 文档 | 说明 |
| --- | --- |
| [INSTALL.md](./INSTALL.md) | 安装、编译与排查 |
| [PROGRESS.md](./PROGRESS.md) | 开发进度与最近修复记录 |
| [CHANGELOG.md](./CHANGELOG.md) | 变更记录 |
| [PERF_NOTES.md](./PERF_NOTES.md) | 缓存分层与性能测量 |
| [ROADMAP.md](./ROADMAP.md) | 产品方向与非目标 |

---

## 快速开始 / Quick Start

```bash
# C++17 直接编译
clang++ -std=c++17 -Wall -Wextra -Wpedantic -pthread \
  -Isrc -Isrc/common -Isrc/core -Isrc/runtime -Ithirds \
  $(find src -name '*.cpp' | tr '\n' ' ') \
  -o /tmp/bazel-deps-analyzer

/tmp/bazel-deps-analyzer --help
/tmp/bazel-deps-analyzer -w /path/to/workspace --target //src/... --unused
```

macOS 若默认 CommandLineTools SDK 与链接器不兼容，请显式指定 Xcode SDK：

```bash
export SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
```

已安装 Bazel / Bazelisk 时也可构建 Bazel target：

```bash
bazel build //:bazel-deps-analyzer
bazel-bin/bazel-deps-analyzer --help
```

---

## 功能 / Features

- **未使用依赖检查**：识别声明但未实际使用的依赖，并给出置信度。
- **循环依赖检测**：发现循环链，支持自环与复合环中的自环。
- **构建耗时分析**：基于 Bazel profile 分析耗时与内存事件。
- **多格式报告**：console / markdown / json / html；不支持的模式/格式组合会明确报错。
- **本地 Web UI**：异步任务、结果预览、任务历史、预设、缓存管理与性能观测。
- **范围控制**：`--target` 限定范围，`--exclude` 可重复排除；测试目标默认不包含，`--tests` 开启。
- **稳定服务生命周期**：有界分析队列、统一关闭、阻塞客户端唤醒、`SIGPIPE` 安全。

---

## CLI 使用 / CLI Usage

### 常用选项

| 选项 | 说明 |
| --- | --- |
| `-w, --workspace PATH` | Bazel 工作区路径；非 `--ui` 模式必需 |
| `--target SCOPE` | 分析范围，默认 `//...` |
| `-e, --exclude PATTERN` | 排除目标或包，可重复 |
| `-t, --tests` | 包含测试目标；默认排除 |
| `-u, --unused` | 分析未使用依赖 |
| `-T, --time` | 分析构建耗时 |
| `-o, --output FILE` | 输出文件 |
| `-f, --format FORMAT` | 报告格式 |
| `--retry-count N` | Bazel 查询失败重试次数，默认 3 |
| `--log-level LEVEL` | `TRACE/DEBUG/INFO/WARN/ERROR/FATAL/OFF`，默认 `WARN` |
| `-q, --quiet` | 仅保留错误日志与结果输出 |
| `--ui` | 启动本地 Web UI |
| `--port PORT` | Web UI 端口，默认 8080 |

默认模式为循环依赖分析；完整选项见 `--help`。

### 示例

```bash
# 循环依赖（默认）
/tmp/bazel-deps-analyzer -w /path/to/workspace

# 未使用依赖，输出 JSON
/tmp/bazel-deps-analyzer -w . --unused -f json -o unused.json

# 限定范围并排除第三方包
/tmp/bazel-deps-analyzer -w . --target //src/... --exclude '//third_party/...' --unused

# 包含测试目标，输出 Markdown
/tmp/bazel-deps-analyzer -w . -t -f markdown -o report.md

# 构建耗时分析
/tmp/bazel-deps-analyzer -w . -T -f json -o build-time.json

# HTML 报告
/tmp/bazel-deps-analyzer -w . --unused -f html -o unused-report.html

# 启动 Web UI
/tmp/bazel-deps-analyzer --ui --port 8080
/tmp/bazel-deps-analyzer -w . --ui
```

---

## Web UI

启动后访问 `http://127.0.0.1:8080`。页面支持填写 workspace、选择模式、配置 Bazel 路径与分析范围。

### 主要能力

- **异步分析**：提交后立即返回任务状态，后台执行并轮询结果。
- **结果视图**：摘要、HTML 预览、原始 JSON。
- **最近任务**：模式、workspace、更新时间、耗时；支持筛选、分页、详情、重跑、载入配置。
- **任务抽屉**：配置/状态/时间/摘要/趋势对比；可复制摘要或导出 JSON / Markdown 快照。
- **趋势对比**：自动选择同 workspace、同模式的最近成功任务作为基线。
- **预设**：保存常用 workspace / bazel / mode / tests / force_refresh，一键运行。
- **工作区记忆**：最近工作区与收藏工作区。
- **缓存面板**：查看响应缓存、依赖上下文、parser 缓存与任务数量，一键清空。
- **性能观测**：依赖准备、分析执行、报告渲染与总耗时。
- **跨重启保留**：最近任务持久化到系统临时目录；不是长期归档系统。

### 推荐工作流

1. 填写 workspace，选择 `cycle` / `unused` / `build-time`。
2. 固定分析套路保存为预设。
3. 在最近任务中优先处理运行中、排队中、失败任务。
4. 打开任务抽屉查看摘要与趋势。
5. 需要分享时复制摘要或导出快照。

---

## 本地 API / Local API

`--ui` 模式启动本地 HTTP 服务：

| 接口 | 说明 |
| --- | --- |
| `GET /` | Web UI 页面 |
| `GET /api/health` | 健康状态 |
| `POST /api/analyze` | 提交分析；缓存命中 `200`，否则 `202 + task_id` |
| `GET /api/tasks/<task_id>` | 任务状态；`?include_result=1` 返回完整结果 |
| `GET /api/tasks` | 最近任务列表；支持 `limit/offset/mode/status/q` |
| `GET /api/cache` | 缓存状态 |
| `POST /api/cache/clear` | 清空缓存 |

`POST /api/analyze` 在队列满或关闭中返回 `503`，错误体包含：

- `code: "analysis_queue_full"`
- `code: "server_shutting_down"`

### 并发与关闭 / Concurrency & Shutdown

- 分析任务由有界 `AnalysisTaskExecutor` 执行：默认 **2 workers + 32 queued**。
- `SIGINT` / `SIGTERM` 触发统一关闭：停止新连接/新任务，唤醒阻塞客户端，等待请求完成，排空/取消排队任务，join 工作线程。
- 运行中的 Bazel 分析自然完成，不强制杀死子进程。
- 忽略 `SIGPIPE`，向已断开连接写响应不会导致服务退出。

---

## 缓存与性能 / Cache & Performance

| 层级 | 行为 |
| --- | --- |
| 响应缓存 | 相同 `workspace + bazel + mode + include_tests + exclude_patterns` 优先复用结果 |
| 跨模式预热 | `cycle` / `unused` 首次执行会一起生成两类报告 |
| 依赖上下文缓存 | 复用已解析 targets、`DependencyGraph`、`CycleDetector` |
| Parser 缓存 | 缓存 Bazel query 解析结果，按工作区指纹失效 |
| 源码分析缓存 | 缓存 include 解析结果，减少重复扫描 |

工作区指纹覆盖 `WORKSPACE` / `MODULE.bazel` / `BUILD*` / `.bzl`，需要时包含源码；失败解析不会写入缓存。  
更详细说明见 [PERF_NOTES.md](./PERF_NOTES.md)。

---

## 验证 / Validation

```bash
# 单元测试（不需要 Bazel）
SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk \
  bash tests/run_tests.sh
bash tests/run_tests.sh --gtest_filter='CycleDetectorTest.*'

# WebServer 生命周期集成测试（fake Bazel，不需要真实 Bazel）
python3 tests/integration/web_server_lifecycle.py /tmp/bazel-deps-analyzer

# 真实 Bazel 集成测试（需要 Bazel/Bazelisk；缺失时明确失败）
BAZEL=/path/to/bazel bash tests/integration/run_bazel_integration.sh

# Web UI smoke（分析任务依赖 Bazel）
bash scripts/smoke_ui.sh

# 微基准 / 缓存基准
bash scripts/benchmark_parser.sh
bash scripts/benchmark_graph.sh
bash scripts/benchmark_source_analyzer.sh
SAMPLES=5 bash scripts/benchmark_cache.sh
SAMPLES=2 bash scripts/benchmark_all.sh
```

说明：

- 需要链接的 `clang++` 命令在 macOS 上可能需要显式 `SDKROOT`。
- 脚本基于自身位置解析仓库根目录，可从任意当前目录调用。
- 默认单元测试不依赖 Bazel；真实 Bazel 集成与部分 smoke/benchmark 需要 Bazel。

---

## FAQ

**为什么点击“运行分析”后没有立即出结果？**  
Web UI 使用后台异步任务，先返回任务状态，再轮询结果。

**为什么会命中缓存？**  
相同请求参数会复用已有结果；需要重跑时开启“强制重新分析”。

**为什么趋势对比没有基线？**  
只有历史中存在同 workspace、同模式的成功任务时才会自动选择基线。

**任务历史重启后会丢失吗？**  
不会。最近任务持久化到系统临时目录，但它不是长期归档系统。

**预设和历史重跑怎么选？**  
固定分析套路用预设；关注某次任务配置和结果上下文用历史详情/重跑。

**快照导出适合什么场景？**  
Markdown 适合分享/日报；JSON 适合脚本处理或保留完整结构。
