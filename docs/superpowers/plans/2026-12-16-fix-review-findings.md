# Review Findings Fix Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 修复 2026-12-16 通读审查发现的编译阻断、运行时死锁、Web UI 回归、循环检测错误、缓存失效、并发/安全问题，并让测试与文档重新可信。

**Architecture:** 保持现有分层不变（common → parser/graph/analysis → output → runtime）。通过小步修复接入现有模块：先恢复构建，再修核心逻辑与 UI，再补安全/并发/选项一致性，最后统一文档和验证脚本。

**Tech Stack:** C++17、内嵌 HTML/CSS/JS Web UI、GoogleTest（`thirds/googletest`）、Bash/Python benchmark 脚本、Bazel query。

**Spec:** 无独立 spec；需求来自上一轮完整代码审查结论（编译错误、BuildTimeAnalyzer 死锁、WebUiPage 缺失容器、循环路径重复端点、缓存指纹缺失、CLI 选项未接线、shell 注入/CORS、并发竞态等）。

## Global Constraints

- 所有实现与提交必须在隔离 worktree `/Users/xie/Desktop/bazel-deps-checker/.worktrees/review-findings` 内完成，禁止改动主工作树 `/Users/xie/Desktop/bazel-deps-checker`。
- 使用 C++17、现有依赖（nlohmann/json、内嵌 googletest），不新增第三方依赖、不引入前端构建系统。
- 本机默认 `xcrun --show-sdk-path` 指向 CommandLineTools SDK 27，与当前 ld 不兼容；所有需要链接的 clang++ 命令必须带 `SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk`。
- 全量编译命令（在 worktree 根目录运行）：
  `SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk clang++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc -Isrc/common -Isrc/core -Isrc/runtime -Ithirds $(find src -name '*.cpp' | tr '\n' ' ') -o /tmp/bazel-deps-analyzer`
- 单元测试命令（在 worktree 根目录运行）：
  `SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk bash tests/run_tests.sh`
- 修复前测试基线：205 tests / 162 passed / 43 failed。Task 4 与 Task 6 完成后必须达到 0 failed；若新增测试，总数随之增加。
- 每个任务只做任务要求的改动；不顺手重构无关代码；注释只在原因不显而易见时添加。
- 每个任务必须：先写/更新测试 → 运行验证 → 仅提交本任务改动 → 输出报告文件。实现者不得派发任何子代理或 reviewer。
- 提交信息使用仓库风格：`[问题修复] ...`、`[优化重构] ...`、`[测试补充] ...`。

---

### Task 1: 恢复全量编译并接入 SourceAnalyzer 统计

**Files:**
- Modify: `src/runtime/WebServer.h`
- Modify: `src/runtime/WebServer.cpp`
- Modify: `src/core/analysis/SourceAnalyzer.h`
- Modify: `src/core/analysis/SourceAnalyzer.cpp`
- Modify: `src/runtime/BazelAnalyzerSDK.cpp`
- Modify: `tests/run_tests.sh`
- Test: `tests/source_analyzer_test.cpp`

**Interfaces:**
- Consumes: 现有 `WebServer`、`SourceAnalyzer::RuntimeStats`、`BazelAnalyzerSDK::Impl::CaptureSourceAnalyzerStats()`。
- Produces: 可编译的 `WebServer.cpp` / `BazelAnalyzerSDK.cpp`；`SourceAnalyzer::RuntimeStats` 新增 `double removable_scan_ms{0.0};`；`tests/run_tests.sh` 覆盖 runtime 源文件。

**Steps:**
- [ ] **Step 1: 修复 WebServer 编译错误**
  - 在 `WebServer.h` 中把匿名命名空间里的 `SignalHandler` 改为 `WebServer` 的私有静态成员 `static void SignalHandler(int signal);`；将 `active_requests_` 声明改为 `mutable std::atomic<int> active_requests_{0};`。
  - 在 `WebServer.cpp` 中删除匿名命名空间内的 `SignalHandler` 定义，新增 `void WebServer::SignalHandler(int signal) { (void)signal; if (!g_server_instance) return; g_server_instance->shutdown_requested_.store(true); int fd = g_server_instance->listen_fd_.load(); if (fd >= 0) { ::close(fd); g_server_instance->listen_fd_.store(-1); } }`。
  - `Run()` 中把 `std::signal(SIGINT, SignalHandler)` / `SIGTERM` 改为 `WebServer::SignalHandler`。
  - `HandleClient` 内 `ClientGuard` 的成员 `const std::atomic<int>& counter;` 改为 `std::atomic<int>& counter;`，这样 const 方法里通过 mutable 成员获得非 const 引用后 `fetch_add/fetch_sub` 可编译。
- [ ] **Step 2: 补齐 SourceAnalyzer 可移除依赖统计**
  - `SourceAnalyzer.h` 的 `RuntimeStats` 增加 `double removable_scan_ms{0.0};`。
  - `SourceAnalyzer::GetRemovableDependencies` 开头记录 `steady_clock::now()`，定义和 `IsDependencyNeeded` 类似的 `record_stats` lambda（锁 `stats_mutex_`，累加 `removable_scan_ms`）；在缓存命中、target 不存在、计算完成三条返回路径都调用它，且不要在持有 `cache_mutex_` 共享锁期间调用。
- [ ] **Step 3: 确保 SDK 采集 source 统计**
  - `BazelAnalyzerSDK::Impl::FinalizePerformance` 开头调用 `CaptureSourceAnalyzerStats();`，使 `source_parse_ms` / `source_target_analysis_ms` / `source_removable_scan_ms` 等进入 `last_performance_`。
- [ ] **Step 4: 让测试构建覆盖 runtime 编译错误**
  - `tests/run_tests.sh` 的 `LIB_SRCS` 增加 `"$ROOT_DIR/src/runtime/BazelAnalyzerSDK.cpp"` 与 `"$ROOT_DIR/src/runtime/WebServer.cpp"`，并在 clang++ 参数加入 `-pthread`（若平台已默认链接也无害）。
- [ ] **Step 5: 补充 SourceAnalyzer 统计断言**
  - 在 `tests/source_analyzer_test.cpp` 的 `RemovableDependenciesIdentifiesUnusedDeps` 末尾增加：
    ```cpp
    auto stats = analyzer->GetRuntimeStats();
    EXPECT_GE(stats.removable_scan_ms, 0.0);
    EXPECT_GT(stats.dependency_check_count, 0u);
    ```
- [ ] **Step 6: 验证编译与聚焦测试**
  - 运行全量编译命令，预期 exit 0（允许既有 warning，但不允许 error）。
  - 运行 `bash tests/run_tests.sh --gtest_filter='SourceAnalyzerTest.*'`（带 SDKROOT），预期全部通过。
  - 说明：此时全量测试仍会有循环 bug / 缺 bazel / max-depth 旧断言导致的既有失败，Task 4、Task 6 会修复。
- [ ] **Step 7: Commit**
  ```bash
  git add src/runtime/WebServer.h src/runtime/WebServer.cpp src/core/analysis/SourceAnalyzer.h src/core/analysis/SourceAnalyzer.cpp src/runtime/BazelAnalyzerSDK.cpp tests/run_tests.sh tests/source_analyzer_test.cpp
  git commit -m "[问题修复] 修复运行时编译错误并补齐源码分析统计"
  ```

---

### Task 2: 修复 BuildTimeAnalyzer 死锁与内存统计

**Files:**
- Modify: `src/core/analysis/BuildTimeAnalyzer.cpp`
- Test: `tests/build_time_analyzer_test.cpp` (new)
- Modify: `tests/run_tests.sh`

**Interfaces:**
- Consumes: `bazel_analyzer::BuildTimeAnalyzer::RunFullAnalysis(const std::vector<std::string>&, bool)` 与 `AnalysisResult`。
- Produces: 无锁重入的 `ClearAnalysis` 路径；正确识别 `10 MB` 内存事件的 `BuildTimeStats.peak_memory_usage`（单位 KB）。

**Steps:**
- [ ] **Step 1: 写失败回归测试**
  - 新建 `tests/build_time_analyzer_test.cpp`，包含：
    ```cpp
    #include <gtest/gtest.h>
    #include <chrono>
    #include <filesystem>
    #include <fstream>
    #include <string>

    #include "analysis/BuildTimeAnalyzer.h"

    namespace fs = std::filesystem;

    namespace {
    struct TempWorkspace {
        fs::path root;
        fs::path original_cwd;
        ~TempWorkspace() {
            std::error_code ec;
            if (!original_cwd.empty()) fs::current_path(original_cwd, ec);
            fs::remove_all(root, ec);
        }
    };
    }  // namespace

    TEST(BuildTimeAnalyzerTest, RunFullAnalysisWithExistingProfileDoesNotDeadlockAndParsesMemory) {
        TempWorkspace ws;
        ws.original_cwd = fs::current_path();
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        ws.root = fs::temp_directory_path() / ("bazel_build_time_test_" + std::to_string(stamp));
        fs::create_directories(ws.root);

        std::ofstream fake_bazel(ws.root / "fake_bazel");
        fake_bazel << "#!/bin/sh\nexit 0\n";
        fake_bazel.close();
        fs::permissions(ws.root / "fake_bazel",
                        fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);

        std::ofstream profile(ws.root / "profile_detailed.json");
        profile << R"({"traceEvents":[
          {"name":"memory usage 10 MB","cat":"other","ph":"X","ts":0,"dur":2000000,"pid":1,"tid":1},
          {"name":"ACTION //pkg:lib compile","cat":"action","ph":"X","ts":0,"dur":3000000,"pid":1,"tid":1}
        ]})";
        profile.close();

        fs::current_path(ws.root);
        bazel_analyzer::BuildTimeAnalyzer analyzer(ws.root.string(), (ws.root / "fake_bazel").string());
        auto result = analyzer.RunFullAnalysis({}, false);

        EXPECT_TRUE(result.success) << result.error_message;
        EXPECT_EQ(result.stats.peak_memory_usage, 10240u);
    }
    ```
  - 在 `tests/run_tests.sh` 的 `SRCS` 增加 `"$ROOT_DIR/tests/build_time_analyzer_test.cpp"`。
- [ ] **Step 2: 验证 RED（用并行/超时防止卡死）**
  - 运行：`python3 -c "import subprocess,sys; r=subprocess.run(['bash','tests/run_tests.sh','--gtest_filter=BuildTimeAnalyzerTest.*'], capture_output=True, text=True, timeout=60); print(r.stdout[-4000:]); print(r.stderr[-2000:]); sys.exit(r.returncode)"`（带 SDKROOT 环境）。
  - 预期：因死锁超时（TimeoutExpired）或断言失败。
- [ ] **Step 3: 拆出 ClearAnalysisLocked 修复死锁**
  - 在 `BuildTimeAnalyzer::Impl` 增加私有 `void ClearAnalysisLocked()`，把现有 `ClearAnalysis()` 加锁后的清理逻辑整体搬入；`ClearAnalysis()` 只负责 `std::lock_guard<std::mutex> lock(analysis_mutex_); ClearAnalysisLocked();`。
  - `LoadAndAnalyze(bool auto_generate_if_missing)` 内把 `ClearAnalysis();` 改为 `ClearAnalysisLocked();`（调用方 `RunFullAnalysis` 已持有 `analysis_mutex_`）。
- [ ] **Step 4: 修复内存事件解析**
  - `AnalyzeMemoryUsage()` 中把正则改为 `R"((\d+)\s*(kb|mb|gb))"`，单位比较改为小写 `"mb"` / `"gb"`；对 `name_lower` 的转换使用 `[](unsigned char c){ return static_cast<char>(std::tolower(c)); }`；解析 `std::stoull` 用局部 try/catch 跳过非法值。
  - `GenerateTimestamp()` 使用 `localtime_r`（非 Windows）/`localtime_s`（Windows）避免 `std::localtime` 线程不安全；包含 `<ctime>` 已存在。
- [ ] **Step 5: 验证 GREEN**
  - 重新运行 Step 2 命令，预期 `BuildTimeAnalyzerTest.*` 通过且不超时。
- [ ] **Step 6: Commit**
  ```bash
  git add src/core/analysis/BuildTimeAnalyzer.cpp tests/build_time_analyzer_test.cpp tests/run_tests.sh
  git commit -m "[问题修复] 修复构建耗时分析死锁与内存事件解析"
  ```

---

### Task 3: 修复 Web UI 最近任务入口与 OutputReport 缺陷

**Files:**
- Modify: `src/runtime/WebUiPage.cpp`
- Modify: `src/runtime/WebServer.h`
- Modify: `src/core/output/OutputReport.cpp`
- Modify: `src/common/cli/CommandLine.cpp`
- Test: `tests/web_ui_page_test.cpp` (new)
- Test: `tests/output_report_test.cpp`
- Test: `tests/command_line_test.cpp`
- Modify: `tests/run_tests.sh`

**Interfaces:**
- Consumes: `WebServer::BuildUiPage()`、`OutputReport::RenderCycleReport`、`OutputReport::RenderBuildTimeReport`、`CommandLineArgs::Validate()`。
- Produces: `WebServer::BuildUiPage()` 改为 public static，供页面回归测试调用；OutputReport 修正最长循环与 JSON 控制字符转义；不支持的 mode/format 组合在 Validate 阶段报错。

**Steps:**
- [ ] **Step 1: 写 Web UI 与报告失败测试**
  - 新建 `tests/web_ui_page_test.cpp`：
    ```cpp
    #include <gtest/gtest.h>
    #include <string>
    #include "runtime/WebServer.h"

    TEST(WebUiPageTest, ExposesTaskHistoryPanelAndWorkspaceActionClasses) {
        const std::string html = WebServer::BuildUiPage();
        EXPECT_NE(html.find("id=\"task-history-panel\""), std::string::npos);
        EXPECT_NE(html.find("getElementById('task-history-panel')"), std::string::npos);
        EXPECT_NE(html.find("favorite-workspace-button"), std::string::npos);
        EXPECT_NE(html.find("recent-workspace-button"), std::string::npos);
    }
    ```
  - 在 `tests/run_tests.sh` 的 `SRCS` 增加 `"$ROOT_DIR/tests/web_ui_page_test.cpp"`。
  - 在 `tests/output_report_test.cpp` 追加：
    ```cpp
    TEST(OutputReportTest, HtmlShowsLongestCycleLength) {
        OutputReport report;
        CycleAnalysis short_cycle;
        short_cycle.cycle = {"//pkg:A", "//pkg:B"};
        short_cycle.cycle_type = CycleType::DIRECT_CYCLE;
        CycleAnalysis long_cycle;
        long_cycle.cycle = {"//pkg:A", "//pkg:B", "//pkg:C", "//pkg:D"};
        long_cycle.cycle_type = CycleType::COMPLEX_CYCLE;
        const std::string html = report.RenderCycleReport({short_cycle, long_cycle}, OutputFormat::HTML);
        EXPECT_NE(html.find("<div class=\"label\">最长循环</div>\n        <div class=\"value\">4</div>"),
                  std::string::npos);
    }

    TEST(OutputReportTest, EscapesControlCharactersInJson) {
        OutputReport report;
        CycleAnalysis analysis;
        analysis.cycle = {std::string("//pkg:bad\x01name")};
        analysis.cycle_type = CycleType::SIMPLE_CYCLE;
        const std::string json = report.RenderCycleReport({analysis}, OutputFormat::JSON);
        EXPECT_NE(json.find("\\u0001"), std::string::npos);
    }

    TEST(OutputReportTest, BuildTimeRejectsUnsupportedFormats) {
        OutputReport report;
        bazel_analyzer::AnalysisResult result;
        EXPECT_THROW(report.RenderBuildTimeReport(result, OutputFormat::CSV), std::invalid_argument);
        EXPECT_THROW(report.RenderBuildTimeReport(result, OutputFormat::DOT), std::invalid_argument);
    }
    ```
  - 在 `tests/command_line_test.cpp` 追加（先在该文件末尾实现前会失败）：
    ```cpp
    TEST(Validate, BuildTimeRejectsCsvFormat) {
        std::string ws = CreateTempWorkspace();
        CommandLineArgs args;
        args.workspace_path = ws;
        args.bazel_binary = "/usr/bin/true";
        args.execute_function = ExecuteFunction::BUILD_TIME_ANALYZE;
        args.output_format = OutputFormat::CSV;
        EXPECT_THROW(args.Validate(), std::invalid_argument);
        RemoveTempWorkspace(ws);
    }
    ```
- [ ] **Step 2: 运行聚焦测试验证 RED**
  - `SDKROOT=... bash tests/run_tests.sh --gtest_filter='WebUiPageTest.*:OutputReportTest.*:Validate.BuildTimeRejectsCsvFormat'` 预期失败/编译错误（`BuildUiPage` 还是 private、容器缺失、报告/转义/格式校验缺失）。
- [ ] **Step 3: 修复 Web UI**
  - `WebServer.h` 把 `static std::string BuildUiPage();` 从 private 移到 public。
  - `WebUiPage.cpp` 的 HTML 在 control-panel 的 `<div class="support-stack">...</div>` 之后、该 `</section>` 之前加入：
    `<div id="task-history-panel" class="task-history-surface"></div>`。
  - 渲染收藏工作区按钮：在 `class="secondary-button workspace-chip favorite ..."` 中追加 `favorite-workspace-button`；渲染最近工作区按钮：在 `class="secondary-button workspace-chip ..."` 中追加 `recent-workspace-button`。保持现有 `data-workspace` 事件处理逻辑不变。
- [ ] **Step 4: 修复 OutputReport**
  - `GenerateCycleHtmlReport` 的“最长循环”改为对 `cycles` 用 `std::max_element` 计算最大 `cycle.size()`，空集合为 0；不要用 `cycles.front()`。
  - `EscapeJsonString` 对 `static_cast<unsigned char>(c) < 0x20` 的字符格式化为 `\\u%04x`（包含 `<cstdio>`/`<cstdlib>` 如需要）。
  - `IsTerminalOutput(const std::ostream& os)` 先判断 `&os != &std::cout` 时返回 false，再按原逻辑检查 `isatty`。
  - `RenderBuildTimeReport` 和 `GenerateBuildTimeReport` 对 `DOT/CSV/SARIF` 抛出 `std::invalid_argument("Build-time reports support console, markdown, json, and html formats only")`。
- [ ] **Step 5: 校验 format/mode 组合**
  - `CommandLineArgs::Validate()` 末尾（target_scope 校验之后）加入：
    - build-time + (DOT/CSV/SARIF) → `throw std::invalid_argument("Output format is not supported for build-time analysis. Use console, markdown, json, or html.")`
    - cycle + CSV → `throw std::invalid_argument("Output format 'csv' is not supported for cycle analysis.")`
- [ ] **Step 6: 验证 GREEN**
  - 运行 Step 2 的聚焦测试，预期全部通过。
  - 额外运行 `SDKROOT=... bash tests/run_tests.sh --gtest_filter='OutputReportTest.*:WebUiPageTest.*'`。
- [ ] **Step 7: Commit**
  ```bash
  git add src/runtime/WebUiPage.cpp src/runtime/WebServer.h src/core/output/OutputReport.cpp src/common/cli/CommandLine.cpp tests/web_ui_page_test.cpp tests/output_report_test.cpp tests/command_line_test.cpp tests/run_tests.sh
  git commit -m "[问题修复] 修复最近任务面板与报告格式边界"
  ```

---

### Task 4: 修复循环路径、自环检测与依赖分层

**Files:**
- Modify: `src/core/graph/DependencyGraph.cpp`
- Modify: `src/core/analysis/CycleDetector.cpp`
- Modify: `src/core/analysis/CycleDetector.h` (only if helper signature changes)
- Modify: `src/core/analysis/SourceAnalyzer.h`
- Test: `tests/cycle_detector_test.cpp`
- Test: `tests/dependency_graph_test.cpp`

**Interfaces:**
- Consumes: `DependencyGraph::FindCycles`、`CycleDetector::AnalyzeCycles/IsDirectCycle/ComputeDependencyLayers/CalculateConfidence`。
- Produces: 3 节点循环路径为 3 个唯一节点（不含重复起点）；自环以 `DIRECT_CYCLE` 汇报；`ComputeDependencyLayers` 返回叶子层在前、上层在后的正确分层；`RemovableDependency::confidence` 默认 `LOW` 且显式 `HIGH` 不被覆盖。

**Steps:**
- [ ] **Step 1: 扩充失败测试**
  - `tests/cycle_detector_test.cpp` 增加：
    ```cpp
    TEST(CycleDetectorTest, SelfLoopIsReportedAsDirectCycle) {
        std::unordered_map<std::string, BazelTarget> targets;
        targets["A"] = MakeTarget("A", "cc_library", {"A"});
        DependencyGraph graph(targets);
        CycleDetector detector(graph, targets, "/tmp/workspace");
        auto cycles = detector.AnalyzeCycles();
        ASSERT_EQ(cycles.size(), 1u);
        EXPECT_EQ(cycles[0].cycle.size(), 1u);
        EXPECT_EQ(cycles[0].cycle_type, CycleType::DIRECT_CYCLE);
    }

    TEST(CycleDetectorTest, DependencyLayersPlaceLeavesFirst) {
        std::unordered_map<std::string, BazelTarget> targets;
        targets["A"] = MakeTarget("A", "cc_library", {"B", "C"});
        targets["B"] = MakeTarget("B", "cc_library", {"D"});
        targets["C"] = MakeTarget("C", "cc_library", {"D"});
        targets["D"] = MakeTarget("D", "cc_library", {});
        DependencyGraph graph(targets);
        CycleDetector detector(graph, targets, "/tmp/workspace");
        auto layers = detector.ComputeDependencyLayers();
        ASSERT_EQ(layers.size(), 3u);
        EXPECT_EQ(layers[0], std::vector<std::string>({"D"}));
        EXPECT_EQ(layers[1], std::vector<std::string>({"B", "C"}));
        EXPECT_EQ(layers[2], std::vector<std::string>({"A"}));
    }
    ```
  - `tests/dependency_graph_test.cpp` 现有 `ThreeNodeCycle.DetectsCycle`、`MultipleCycles.OverlappingCycles` 保持不改，它们会由本次修复转绿。
- [ ] **Step 2: 验证 RED**
  - `SDKROOT=... bash tests/run_tests.sh --gtest_filter='ThreeNodeCycle.*:MultipleCycles.*:CycleDetectorTest.*'`，预期 3 个既有 + 2 个新增用例失败。
- [ ] **Step 3: 修复 DFS 循环路径**
  - `DependencyGraph::FindCyclesDFS` 中，在构造回溯路径时删除 `cycle.push_back(node);`：保留 `while (current != neighbor) { cycle.push_back(current); current = parent[current]; }` 后 `cycle.push_back(neighbor);` 再 `std::reverse(cycle.begin(), cycle.end());`。结果每个节点只出现一次。
- [ ] **Step 4: 支持自环与分类**
  - `CycleDetector::AnalyzeCycles` 删除 `if (cycle.size() >= 2)` 过滤，改为 `if (!cycle.empty()) analyses.push_back(ClassifyCycleCached(cycle));`。
  - `CycleDetector::IsDirectCycle` 开头处理：`if (cycle.size() == 1) return graph_.HasDirectEdge(cycle[0], cycle[0]);`，保留原有 size==2 逻辑。
- [ ] **Step 5: 修复 ComputeDependencyLayers**
  - 用 Kahn 正确实现：`remaining_deps[name]` 初始化为 `name` 在 `targets_` 内的直接依赖数量；`reverse_map[dep].push_back(name)`；初始化队列为 `remaining_deps==0` 的节点且 `level[name]=0`。
  - 弹出节点 `dep` 后遍历 `reverse_map[dep]` 的 dependent，`--remaining_deps[dependent]`；归零时 `level[dependent] = max(level[d] + 1 for d in direct deps of dependent if level.count(d))` 并推入队列；同时更新 `max_level`。
  - 不要保留当前错误的“遍历 node 的 deps 并给 dep 赋 level = node_level + 1”块。
  - 循环内未入队节点（`remaining_deps > 0 && !level.count(name)`）赋 `max_level + 1`，最后分层并排序（现有尾部逻辑保留）。
- [ ] **Step 6: 修复 confidence 计算**
  - `SourceAnalyzer.h` 的 `RemovableDependency` 中把 `ConfidenceLevel confidence;` 改为 `ConfidenceLevel confidence{ConfidenceLevel::LOW};`。
  - `CycleDetector::CalculateConfidence`：把 `dep.reason` 复制为小写；若 `dep.confidence == ConfidenceLevel::HIGH` 直接返回 `HIGH`；若小写 reason 含 `"headers"` 返回 `HIGH`；若小写 reason 含 `"target"` 或 `dep.confidence == ConfidenceLevel::MEDIUM` 返回 `MEDIUM`；否则 `LOW`。这样 `cc_binary` 经源码分析给出的 `HIGH` 不会被覆盖为 `LOW`。
- [ ] **Step 7: 验证 GREEN**
  - 运行 `SDKROOT=... bash tests/run_tests.sh --gtest_filter='ThreeNodeCycle.*:MultipleCycles.*:CycleDetectorTest.*:DependencyGraphTest.*'` 以及全量 `bash tests/run_tests.sh`（此时 CLI 缺 bazel 相关失败仍存在，但循环相关必须全绿）。
- [ ] **Step 8: Commit**
  ```bash
  git add src/core/graph/DependencyGraph.cpp src/core/analysis/CycleDetector.cpp src/core/analysis/CycleDetector.h src/core/analysis/SourceAnalyzer.h tests/cycle_detector_test.cpp tests/dependency_graph_test.cpp
  git commit -m "[问题修复] 修复循环路径与依赖分层计算"
  ```

---

### Task 5: 统一工作区指纹、缓存失效与 Bazel 失败识别

**Files:**
- Create: `src/common/WorkspaceFingerprint.h`
- Create: `src/common/WorkspaceFingerprint.cpp`
- Modify: `src/core/parser/AdvancedBazelQueryParser.cpp`
- Modify: `src/runtime/BazelAnalyzerSDK.cpp`
- Modify: `src/runtime/WebServer.cpp`
- Test: `tests/workspace_fingerprint_test.cpp` (new)
- Test: `tests/parser_test.cpp` (new)
- Modify: `tests/run_tests.sh`

**Interfaces:**
- Consumes: `PipeCommandExecutor::executeWithStatus`（已存在）。
- Produces:
  - `std::string ComputeWorkspaceFingerprint(const std::string& workspace_path, bool include_sources);`（声明于 `WorkspaceFingerprint.h`，定义于 `.cpp`）。
  - `AdvancedBazelQueryParser::ExecuteBazelCommand` 在 Bazel 退出码非 0 时抛 `std::runtime_error`。
  - `AdvancedBazelQueryParser::ParseWithComprehensiveQuery` 让命令异常向上抛给 `ParseWorkspace` 的 fallback 逻辑。
  - Web 响应缓存 key 和 SDK dependency-context key 都包含对应工作区指纹。

**Steps:**
- [ ] **Step 1: 写指纹与 parser 失败测试**
  - 新建 `tests/workspace_fingerprint_test.cpp`：
    ```cpp
    #include <gtest/gtest.h>
    #include <chrono>
    #include <filesystem>
    #include <fstream>
    #include "common/WorkspaceFingerprint.h"

    namespace fs = std::filesystem;

    TEST(WorkspaceFingerprintTest, TracksSourcesOnlyWhenRequested) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path root = fs::temp_directory_path() / ("bazel_fp_test_" + std::to_string(stamp));
        fs::create_directories(root / "src");
        { std::ofstream(root / "WORKSPACE") << "workspace(name = \"t\")\n"; }
        { std::ofstream(root / "BUILD") << "cc_library(name = \"lib\")\n"; }
        { std::ofstream(root / "src" / "a.cc") << "int a() { return 1; }\n"; }

        const std::string build_only_1 = ComputeWorkspaceFingerprint(root.string(), false);
        const std::string with_sources_1 = ComputeWorkspaceFingerprint(root.string(), true);
        EXPECT_FALSE(build_only_1.empty());
        EXPECT_EQ(build_only_1, ComputeWorkspaceFingerprint(root.string(), false));
        EXPECT_EQ(with_sources_1, ComputeWorkspaceFingerprint(root.string(), true));

        { std::ofstream(root / "src" / "a.cc") << "int a() { return 2; }\n"; }
        EXPECT_EQ(build_only_1, ComputeWorkspaceFingerprint(root.string(), false));
        EXPECT_NE(with_sources_1, ComputeWorkspaceFingerprint(root.string(), true));

        { std::ofstream(root / "BUILD") << "cc_library(name = \"lib\", srcs = [\"src/a.cc\"])\n"; }
        EXPECT_NE(build_only_1, ComputeWorkspaceFingerprint(root.string(), false));
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    ```
  - 新建 `tests/parser_test.cpp`：
    ```cpp
    #include <gtest/gtest.h>
    #include <chrono>
    #include <filesystem>
    #include <fstream>
    #include "parser/AdvancedBazelQueryParser.h"

    namespace fs = std::filesystem;

    TEST(ParserTest, NonZeroBazelExitProducesNoTargetsAndParseErrors) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path root = fs::temp_directory_path() / ("bazel_parser_test_" + std::to_string(stamp));
        fs::create_directories(root);
        { std::ofstream(root / "WORKSPACE") << ""; }
        AdvancedBazelQueryParser parser(root.string(), "/usr/bin/false", "//...");
        auto targets = parser.ParseWorkspace();
        EXPECT_TRUE(targets.empty());
        EXPECT_GT(parser.GetParseStatistics().parse_errors, 0u);
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    ```
  - `tests/run_tests.sh` 的 `LIB_SRCS` 增加 `"$ROOT_DIR/src/common/WorkspaceFingerprint.cpp"`，`SRCS` 增加这两个测试文件。
- [ ] **Step 2: 验证 RED**
  - 聚焦运行 `WorkspaceFingerprintTest.*:ParserTest.*`，预期指纹测试因缺少头文件/实现失败（或实现前编译失败）；parser 测试在无退出码校验时会把 `[Exit code: 1]` 当目标输出而失败。
- [ ] **Step 3: 实现 WorkspaceFingerprint**
  - 新建 `src/common/WorkspaceFingerprint.h` 声明上述函数，包含 `<string>`。
  - 新建 `src/common/WorkspaceFingerprint.cpp`：用 `std::filesystem` 递归收集（`skip_permission_denied`），跳过目录名 `.git`、`bazel-bin`、`bazel-out`、`bazel-testlogs`、`.cache`（通过 `disable_recursion_pending()`）；
  - 始终收集 `WORKSPACE` / `WORKSPACE.bazel` / `MODULE.bazel`（存在时）、名为 `BUILD` / `BUILD.bazel` 的文件、`.bzl` 文件；当 `include_sources == true` 时额外收集 `.c/.cc/.cpp/.cxx/.c++/.h/.hh/.hpp/.hxx/.h++/.inc/.inl/.m/.mm` 扩展名文件。
  - 每个条目记录 `relative_path.generic_string()`、`file_size`、`last_write_time().time_since_epoch().count()`，按相对路径排序后用 FNV-1a 64-bit 混入路径字符串（逐字节）、size、mtime；返回 16 位小写十六进制字符串。
- [ ] **Step 4: 替换重复指纹实现**
  - `AdvancedBazelQueryParser.cpp` 删除匿名 `BuildWorkspaceFingerprint`，改为调用 `ComputeWorkspaceFingerprint(workspace_path, /*include_sources=*/false)`（包含 `.bzl` 和路径+size+mtime）。
  - `BazelAnalyzerSDK.cpp` 删除匿名 `BuildWorkspaceFingerprint`，改为调用 `ComputeWorkspaceFingerprint(workspace_path, /*include_sources=*/true)`。
  - `WebServer::BuildCacheKey` 在现有 key 末尾追加 `'\n' + ComputeWorkspaceFingerprint(args.workspace_path, true)`；在 WebServer.cpp 包含 `common/WorkspaceFingerprint.h`。
- [ ] **Step 5: 校验 Bazel 退出码并让失败回退**
  - `AdvancedBazelQueryParser::ExecuteBazelCommand` 改为调用 `PipeCommandExecutor::executeWithStatus(full_command)`；若 `exit_code != 0` 抛出 `std::runtime_error("Bazel command failed with exit code " + std::to_string(exit_code) + ": " + command)`；成功返回 output。
  - `ParseWithComprehensiveQuery` 去掉包住 `ExecuteBazelCommand` 的 try/catch，让异常传回 `ParseWorkspace` 触发 concurrent fallback。
- [ ] **Step 6: 验证 GREEN**
  - 运行 `SDKROOT=... bash tests/run_tests.sh --gtest_filter='WorkspaceFingerprintTest.*:ParserTest.*'`，预期全绿。
- [ ] **Step 7: Commit**
  ```bash
  git add src/common/WorkspaceFingerprint.h src/common/WorkspaceFingerprint.cpp src/core/parser/AdvancedBazelQueryParser.cpp src/runtime/BazelAnalyzerSDK.cpp src/runtime/WebServer.cpp tests/workspace_fingerprint_test.cpp tests/parser_test.cpp tests/run_tests.sh
  git commit -m "[问题修复] 统一工作区指纹并识别 Bazel 命令失败"
  ```

---

### Task 6: 接通 CLI 选项并稳定无 Bazel 环境测试

**Files:**
- Modify: `src/common/cli/CommandLine.h`
- Modify: `src/common/cli/CommandLine.cpp`
- Modify: `src/main.cpp`
- Modify: `src/core/parser/AdvancedBazelQueryParser.h`
- Modify: `src/core/parser/AdvancedBazelQueryParser.cpp`
- Modify: `src/runtime/BazelAnalyzerSDK.cpp`
- Modify: `src/runtime/WebServer.cpp`
- Modify: `tests/command_line_test.cpp`
- Modify: `tests/parser_test.cpp`
- Modify: `README.md`
- Modify: `INSTALL.md` (only if option text exists)

**Interfaces:**
- Consumes: Task 5 的 `ExecuteBazelCommand` 退出码检查、`ComputeWorkspaceFingerprint`。
- Produces:
  - `AdvancedBazelQueryParser` 构造签名：
    `AdvancedBazelQueryParser(const std::string& workspace_path, const std::string& bazel_binary = "bazel", const std::string& target_scope = "//...", bool include_tests = false, const std::vector<std::string>& exclude_patterns = {}, int retry_count = 3);`
  - 新增 `static bool MatchesTargetPattern(const std::string& label, const std::string& pattern);`
  - CLI 支持 `--tests`、`--exclude`、`--log-level`、`--quiet`、`--retry-count` 实际生效；移除未实现的 `--max-depth`、`--cache-dir` 选项和字段。
  - SDK 构造 parser 时传入 `include_tests`、`exclude_patterns`、`retry_count`，context cache key 包含这些参数。

**Steps:**
- [ ] **Step 1: 更新/新增 CLI 与 parser 测试**
  - `tests/parser_test.cpp` 增加（先实现静态函数前会编译失败）：
    ```cpp
    TEST(ParserTest, MatchesTargetPattern) {
        EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/..."));
        EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo:lib", "//foo/..."));
        EXPECT_FALSE(AdvancedBazelQueryParser::MatchesTargetPattern("//foobar:lib", "//foo/..."));
        EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/bar:*"));
        EXPECT_FALSE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/bar:other"));
        EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/bar:lib"));
        EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//..."));
    }
    ```
  - `tests/command_line_test.cpp` 做以下修改：
    - `ParseArgs` 在用户参数没有 `-b`/`--bazel_path` 时自动追加 `{"-b", "/usr/bin/true"}`（在 `MakeArgv` 前拼好 vector），保证无 bazel 机器上 `Validate()` 通过。
    - `ParseBazelPath.SetsBazelBinary` 改为传 `"-b", "/usr/bin/true"` 并断言 `args.bazel_binary == "/usr/bin/true"`；`ShortFlag_SetsBazelBinary` 改为 `"-b", "/bin/echo"` 并断言 `"/bin/echo"`；`DefaultIsBazel` 允许自动追加的 `/usr/bin/true`，或改为显式传 `-b /usr/bin/true` 并断言（删除默认 bazel 断言或改成直接构造 `CommandLineArgs` 检查默认值 `args.bazel_binary == "bazel"`）。
    - `InvalidOptions.NegativeMaxDepth_ThrowsInvalidArg` 删除（`-1` 已是合法 unlimited；若保留，测试 `--max-depth -2` 但本任务会移除 `--max-depth`，因此直接删除该用例）。
    - 删除整个 `ParseMaxDepth` 测试套件；`PrintHelp.OutputsMaxDepthOption` 改为 `PrintHelp.DoesNotAdvertiseUnsupportedMaxDepthOption` 并断言 `output.find("--max-depth") == npos`。
    - `CombinedFlags.MultipleFlagsTogether` 去掉 `"--max-depth", "5"` 及 `EXPECT_EQ(args.max_depth, 5)`。
    - 更新 `Validate.ValidBazelWorkspace_Succeeds` 使用 `args.bazel_binary = "/usr/bin/true"`。
- [ ] **Step 2: 验证 RED**
  - 运行 `SDKROOT=... bash tests/run_tests.sh --gtest_filter='ParserTest.MatchesTargetPattern:Parse*.*:InvalidOptions.*:Validate.*:CombinedFlags.*'`；预期由于 `MatchesTargetPattern` 尚不存在、CLI 选项未接/未移除而失败或编译失败。
- [ ] **Step 3: Parser 选项与过滤**
  - `AdvancedBazelQueryParser.h` 增加新构造参数与成员 `bool include_tests_`, `std::vector<std::string> exclude_patterns_`, `int retry_count_`；添加 `static bool MatchesTargetPattern(const std::string& label, const std::string& pattern);` 与私有 `void FilterTargets(std::unordered_map<std::string, BazelTarget>& targets) const;`。
  - `BuildParserCacheKey` 把 `include_tests`、按顺序拼接的 exclude patterns 加入 key（用 `\n` 分隔），确保不同选项不串缓存。
  - `MatchesTargetPattern` 规则：
    - `//...` 匹配所有以 `//` 开头的 label；
    - 以 `/...` 结尾的 pattern：prefix 去掉末尾 `/...`；label 等于 prefix、或以 `prefix + "/"` 开头、或以 `prefix + ":"` 开头视为匹配（`//foo/...` 匹配 `//foo:lib` 与 `//foo/bar:lib`，不匹配 `//foobar:lib`）；
    - 含 `:*` 的 pattern：取 `:*` 前 prefix，label 以 `prefix + ":"` 开头匹配；
    - 其他按精确字符串相等判断。
  - `FilterTargets`：对每个 target，若 `!include_tests_` 且（`rule_type` 含 `"test"` 或 name 以 `"_test"` 结尾）则删除；若 full_label 命中任一 exclude pattern 则删除。在 `ParseWorkspace` 缓存写入前和重新从缓存返回前（缓存存的是已过滤结果即可）调用一次 `FilterTargets(targets)`。
  - `ParseWorkspace` 构造器：原 3 参数调用兼容（默认 `include_tests=false`、无 exclude、`retry_count=3`）。
- [ ] **Step 4: 重试逻辑**
  - `ExecuteBazelCommand`：由 Task 5 的“调用 `executeWithStatus` 并检查 exit_code”改为尝试循环：总尝试 `std::max(0, retry_count_) + 1` 次；每次调用 `PipeCommandExecutor::executeWithStatus(full_command)`；exit_code==0 返回输出；否则若还有尝试则 `LOG_WARN` 并 `std::this_thread::sleep_for(std::chrono::milliseconds(100))`；全部失败抛 `std::runtime_error`。
- [ ] **Step 5: SDK 与 WebServer 传参**
  - `BazelAnalyzerSDK.cpp`：`AdvancedBazelQueryParser` 构造改为传入 `args.target_scope, args.include_tests, args.exclude_patterns, args.retry_count`；`BuildDependencyContextKey` 追加 `include_tests` 和按顺序拼接的 `exclude_patterns`（`\n` 分隔）。
  - `WebServer.cpp::BuildCacheKey` 在已有 `include_tests` 后追加 `exclude_patterns` 拼接（保持 Task 5 的 workspace fingerprint 也在 key 中）。
- [ ] **Step 6: 移除未实现选项并接好 log/quiet**
  - `CommandLine.h/.cpp`：
    - 删除 `max_depth`、`cache_dir` 字段，以及解析 `--max-depth`、`--cache-dir` 的分支、`LoadFromConfig` 中对应读取、`PrintDryRunInfo` 中对应输出、`PrintHelp`/bash/zsh/fish completion 中对应条目。
    - 保留 `--exclude`、`--tests`、`--retry-count`、`--log-level`、`--quiet` 并确认帮助文本准确。
  - `main.cpp`：在创建 WebServer/SDK 前根据 `args.log_level` 设置 `Logger::getInstance().setLogLevel(...)`：
    - 支持大小写不敏感的 `TRACE/DEBUG/INFO/WARN/ERROR/FATAL/OFF`；非法值抛 `std::invalid_argument("Invalid log level: " + args.log_level)`（会被 main 的 invalid_argument catch 输出）。
    - 若 `args.verbose` 为 true 且未要求更低级别，则用 `LogLevel::DEBUG`；建议规则：`verbose ? DEBUG : Parse(args.log_level)`。
    - 若 `args.quiet` 为 true：`Logger::getInstance().setLogLevel(LogLevel::ERROR)` 且 `setConsoleLogLevel(LogLevel::ERROR)`，仅保留错误日志，结果报告仍正常输出。
- [ ] **Step 7: 文档同步**
  - `README.md` 的功能/参数说明与实际一致：补充 `--exclude`、默认不包含测试目标、`--tests` 开启；删除/避免宣传 `--max-depth`、`--cache-dir`。若 `INSTALL.md` 出现这些选项同步删除。
- [ ] **Step 8: 验证 GREEN**
  - 运行全量测试 `SDKROOT=... bash tests/run_tests.sh`，预期 0 failed（若循环测试在 Task 4 已修）。
  - 运行全量编译命令，预期 exit 0。
- [ ] **Step 9: Commit**
  ```bash
  git add src/common/cli/CommandLine.h src/common/cli/CommandLine.cpp src/main.cpp src/core/parser/AdvancedBazelQueryParser.h src/core/parser/AdvancedBazelQueryParser.cpp src/runtime/BazelAnalyzerSDK.cpp src/runtime/WebServer.cpp tests/command_line_test.cpp tests/parser_test.cpp README.md INSTALL.md
  git commit -m "[问题修复] 接通分析选项并清理未实现参数"
  ```

---

### Task 7: 安全加固（shell 转义、严格校验、移除通配 CORS）

**Files:**
- Create: `src/common/ShellQuote.h`
- Modify: `src/common/cli/CommandLine.cpp`
- Modify: `src/core/parser/AdvancedBazelQueryParser.h`
- Modify: `src/core/parser/AdvancedBazelQueryParser.cpp`
- Modify: `src/core/analysis/BuildTimeAnalyzer.cpp`
- Modify: `src/runtime/WebServer.cpp`
- Test: `tests/shell_quote_test.cpp` (new)
- Modify: `tests/command_line_test.cpp`
- Modify: `tests/run_tests.sh`

**Interfaces:**
- Consumes: 无（新 header-only `ShellQuote.h`）。
- Produces:
  - `std::string ShellQuote(const std::string& value);`（POSIX 单引号转义：`'` → `'\''`，整体包在单引号中）。
  - `IsValidTargetScope` 只接受安全字符；`CommandExists` 不调用 shell；Parser 与 BuildTimeAnalyzer 的 shell 命令全部转义；Parser 不再修改进程 cwd；WebServer 不发送通配 CORS 头。

**Steps:**
- [ ] **Step 1: 新增测试**
  - 新建 `tests/shell_quote_test.cpp`：
    ```cpp
    #include <gtest/gtest.h>
    #include "common/ShellQuote.h"

    TEST(ShellQuoteTest, QuotesSpacesAndSingleQuotes) {
        EXPECT_EQ(ShellQuote("simple"), "'simple'");
        EXPECT_EQ(ShellQuote("a b"), "'a b'");
        EXPECT_EQ(ShellQuote("it's"), "'it'\\''s'");
        EXPECT_EQ(ShellQuote("; rm -rf /"), "'; rm -rf /'");
    }
    ```
  - `tests/run_tests.sh` 的 `SRCS` 增加 `"$ROOT_DIR/tests/shell_quote_test.cpp"`。
  - `tests/command_line_test.cpp` 增加：
    ```cpp
    TEST(Validate, RejectsShellMetacharactersInTargetScope) {
        std::string ws = CreateTempWorkspace();
        CommandLineArgs args;
        args.workspace_path = ws;
        args.bazel_binary = "/usr/bin/true";
        args.target_scope = "//foo/...'; rm -rf /";
        EXPECT_THROW(args.Validate(), std::invalid_argument);
        RemoveTempWorkspace(ws);
    }
    ```
- [ ] **Step 2: 验证 RED**
  - 运行 `--gtest_filter='ShellQuoteTest.*:Validate.RejectsShellMetacharactersInTargetScope'`，预期因头文件缺失/校验缺失失败。
- [ ] **Step 3: ShellQuote 工具**
  - 新建 `src/common/ShellQuote.h`，inline 实现上述函数，包含 `<string>`。
- [ ] **Step 4: CommandLine 安全修复**
  - `CommandLine.cpp` 中 `CommandExists` 改为纯 filesystem PATH 扫描：读取 `getenv("PATH")`，按 `:` 分割，对每个目录拼 `dir/cmd`，用 `fs::exists` + `::access(path.c_str(), X_OK) == 0` 判断；包含 `<unistd.h>`（非 Windows）或 `<filesystem>` 已有。若在 Windows 用 `#ifndef _WIN32`/fallback，当前项目 POSIX。
  - `IsValidTargetScope` 在原有结构检查后，遍历 `scope.substr(2)`：允许 `std::isalnum(static_cast<unsigned char>(c))` 或 `_ . / : @ - + *`；其他字符返回 false（拒绝空白、引号、`;`、`$`、反引号、`|`、`&`、`()`、换行等）。
- [ ] **Step 5: Parser 去除全局 cwd 并转义**
  - 引入 `common/ShellQuote.h`。
  - 删除 `ChangeToWorkspaceDirectory()` / `RestoreOriginalDirectory()` 及 `original_dir` 成员（header + cpp 定义与 `ParseWorkspace` 调用）；`ParseWorkspace` 不再 `fs::current_path`。
  - `ExecuteBazelCommand` 构造：`std::string full_command = "cd " + ShellQuote(workspace_path) + " && " + ShellQuote(bazel_binary) + " " + command;`（若 `workspace_path` 为空则省略 cd）。保持 Task 5/6 的 exit_code 重试逻辑。
- [ ] **Step 6: BuildTimeAnalyzer 转义**
  - 包含 `common/ShellQuote.h`。
  - `ValidateBazelBinary`：`test_command = "cd " + ShellQuote(workspace_path_) + " && " + ShellQuote(bazel_binary_) + " version"`（workspace 为空或 "." 时只保留 `ShellQuote(bazel_binary_) + " version"`）。
  - `BuildFullBazelCommand`：`cmd << ShellQuote(bazel_binary_) << " build";` 每个 target 用 `ShellQuote(target)`；profile 路径替换为 `--profile=` + `ShellQuote(absolute_profile_path)`。
  - `ExecuteBazelCommand`：`full_command = "cd " + ShellQuote(workspace_path_) + " && " + command;`（workspace 为空或 "." 时不加前缀）。
- [ ] **Step 7: 移除通配 CORS**
  - `WebServer::SendResponse` 删除 `Access-Control-Allow-Origin: *`、`Access-Control-Allow-Methods`、`Access-Control-Allow-Headers` 三行；同源 UI 不需要 CORS。保留 `Connection: close` 等。
- [ ] **Step 8: 验证 GREEN**
  - 运行 `SDKROOT=... bash tests/run_tests.sh --gtest_filter='ShellQuoteTest.*:Validate.*'`，预期全绿；随后全量 `bash tests/run_tests.sh` 预期 0 failed（Task 6 完成后）。
- [ ] **Step 9: Commit**
  ```bash
  git add src/common/ShellQuote.h src/common/cli/CommandLine.cpp src/core/parser/AdvancedBazelQueryParser.h src/core/parser/AdvancedBazelQueryParser.cpp src/core/analysis/BuildTimeAnalyzer.cpp src/runtime/WebServer.cpp tests/shell_quote_test.cpp tests/command_line_test.cpp tests/run_tests.sh
  git commit -m "[问题修复] 加固命令执行与本地服务边界"
  ```

---

### Task 8: 并发缓存与 WebServer 生命周期加固

**Files:**
- Modify: `src/core/analysis/CycleDetector.cpp`
- Modify: `src/core/analysis/CycleDetector.h` (only if helper signatures change)
- Modify: `src/runtime/WebServer.h`
- Modify: `src/runtime/WebServer.cpp`
- Test: `tests/cycle_detector_test.cpp`

**Interfaces:**
- Consumes: 现有 `cache_mutex_`、`tasks_mutex_`、`active_requests_`。
- Produces: `CycleDetector` 的所有可变缓存访问均受 `cache_mutex_` 保护；`WebServer` 在 `Run()` 结束前 join 后台分析线程；`active_requests_` 在创建 client 线程前递增；退出流程等待请求与任务线程，避免 `this` 悬空。

**Steps:**
- [ ] **Step 1: 添加并发稳定性回归测试**
  - `tests/cycle_detector_test.cpp` 增加（包含 `<future>`）：
    ```cpp
    TEST(CycleDetectorTest, ConcurrentCycleQueriesAreStable) {
        std::unordered_map<std::string, BazelTarget> targets;
        targets["A"] = MakeTarget("A", "cc_library", {"B"});
        targets["B"] = MakeTarget("B", "cc_library", {"C"});
        targets["C"] = MakeTarget("C", "cc_library", {"A"});
        DependencyGraph graph(targets);
        CycleDetector detector(graph, targets, "/tmp/workspace");

        std::vector<std::future<size_t>> futures;
        for (int i = 0; i < 4; ++i) {
            futures.push_back(std::async(std::launch::async, [&detector]() {
                size_t total = 0;
                for (int j = 0; j < 25; ++j) {
                    total += detector.AnalyzeCycles().size();
                    total += detector.GetCycleStatistics().total_cycles;
                }
                return total;
            }));
        }
        for (auto& future : futures) {
            EXPECT_EQ(future.get(), 50u);  // 25 * (1 cycle + 1 stat)
        }
    }
    ```
- [ ] **Step 2: 验证 RED/稳定性基线**
  - 运行 `--gtest_filter='CycleDetectorTest.ConcurrentCycleQueriesAreStable'`（修复前可能偶然通过但存在数据竞态；此测试作为后续回归保护）。
- [ ] **Step 3: 加锁 CycleDetector 边缘缓存**
  - `AnalyzeDependencyAtCodeLevel`：共享锁查 `code_level_cache_` 命中时返回拷贝；未命中时先在无锁状态下调用 `source_analyzer_->GetRemovableDependencies(from)`，随后在 `std::unique_lock<std::shared_mutex> lock(cache_mutex_)` 内把该 from 的全部结果写入 `code_level_cache_[from]`，返回时按值拷贝命中项或空 vector；不要在持锁期间调用 `SourceAnalyzer`。
  - `AnalyzeDependencyAtTargetLevel`：共享锁查缓存并拷贝命中；计算过程保持无锁（只读 graph/targets）；写入 `target_level_cache_` 时加 unique lock；返回 `results` 拷贝而不是引用。
  - `IsCriticalDependency`：共享锁查 `critical_dependency_cache_`；计算后 unique lock `StoreBoolResult`；返回 bool 值。
  - `IsOnCriticalBuildPath`：整段计算用 `std::unique_lock<std::shared_mutex> lock(cache_mutex_)` 保护 `critical_path_computed_` 与 `critical_path_targets_`（内部只调用 graph 只读方法）。
  - `GetCycleStatistics`：先无条件调用 `AnalyzeCycles()`（其内部已有缓存与锁），再在 shared lock 下拷贝 `cached_cycles_`。
  - `CompareWithPrevious`：先 `AnalyzeCycles()`，然后在 shared lock 下拷贝 `cached_cycles_` 到局部 `current_cycles`，后续只读局部变量；不再无锁访问 `cycles_cached_`/`cached_cycles_`。
- [ ] **Step 4: WebServer 线程生命周期**
  - `WebServer.h` 增加 `mutable std::mutex task_threads_mutex_; mutable std::vector<std::thread> task_threads_;` 与 `void JoinTaskThreads();`；声明 `~WebServer();`。
  - `WebServer.cpp` 实现 `JoinTaskThreads()`：在锁内 swap 出 vector，释放锁后对每个 `joinable()` 线程 `join()`。析构函数调用 `JoinTaskThreads()`。
  - `Run()` 在等待 `active_requests_` 并关闭 listen socket 后调用 `JoinTaskThreads()`，再输出 shutdown complete。
  - `HandleAnalyzeRequest` 中把 detached task 线程改为创建 `std::thread` 后在 `task_threads_mutex_` 保护下 `push_back(std::move(thread))`。
  - `Run()` accept 成功后先 `active_requests_.fetch_add(1)` 再创建 detached client 线程；若线程创建抛异常则 `active_requests_.fetch_sub(1)`、关闭 fd 并继续；`HandleClient` 开头删除原有 `active_requests_.fetch_add(1)`，ClientGuard 继续负责 `fetch_sub(1)`。
- [ ] **Step 5: 验证 GREEN**
  - 运行 `SDKROOT=... bash tests/run_tests.sh --gtest_filter='CycleDetectorTest.*'` 与全量 `bash tests/run_tests.sh`，预期 0 failed。
  - 全量编译命令预期 exit 0（检查新增成员/析构无编译问题）。
- [ ] **Step 6: Commit**
  ```bash
  git add src/core/analysis/CycleDetector.cpp src/core/analysis/CycleDetector.h src/runtime/WebServer.h src/runtime/WebServer.cpp tests/cycle_detector_test.cpp
  git commit -m "[问题修复] 加固并发缓存访问与 Web 任务线程生命周期"
  ```

---

### Task 9: 脚本与文档收口及最终验证

**Files:**
- Modify: `scripts/benchmark_cache.sh`
- Modify: `scripts/benchmark_graph.sh`
- Modify: `scripts/benchmark_parser.sh`
- Modify: `scripts/benchmark_source_analyzer.sh`
- Modify: `scripts/smoke_ui.sh`
- Modify: `README.md`
- Modify: `PROGRESS.md`
- Modify: `CHANGELOG.md`
- Modify: `tests/run_tests.sh` (if needed for cwd/pthread)

**Interfaces:**
- Consumes: 前 8 个任务完成后的构建与测试命令。
- Produces: 编译脚本从任意 cwd 都能找到 `$ROOT_DIR/src` 头文件（`-I"$ROOT_DIR/src"` 等）；文档与实际功能/测试现状一致；最终全量编译 + 全量单元测试 + Web UI 首页 smoke 均通过（无 Bazel 时仅健康检查页面渲染，不提交需要 Bazel 的分析任务）。

**Steps:**
- [ ] **Step 1: 修复 benchmark/smoke 脚本 include 路径**
  - 上述脚本中所有 `-Isrc -Isrc/common -Isrc/core -Isrc/runtime -Ithirds` 改为 `-I"$ROOT_DIR/src" -I"$ROOT_DIR/src/common" -I"$ROOT_DIR/src/core" -I"$ROOT_DIR/src/runtime" -I"$ROOT_DIR/thirds"`。
  - `scripts/smoke_ui.sh` 的 `/api/analyze` 任务依赖 bazel，保持原逻辑；增加一个仅检查 `/` 页面包含 `task-history-panel` 的步骤（在 health 检查后：`curl -fsS http://127.0.0.1:${PORT}/ | grep -q 'id="task-history-panel"'`），不改变后续分析步骤。
- [ ] **Step 2: 文档同步**
  - `README.md`：确保 Web UI / CLI 描述与实现一致（`--tests`/`--exclude` 生效、默认不含测试目标、无 `--max-depth`/`--cache-dir` 宣传）；验证脚本说明与测试命令加入 `tests/run_tests.sh`。
  - `PROGRESS.md`：添加 2026-12-16 会话记录，列出修复项与验证结果；更新“当前已知环境现实/测试框架”描述（现在有单元测试与微基准）。
  - `CHANGELOG.md` 的 Unreleased 下补充本次修复摘要。
- [ ] **Step 3: 最终验证**
  - 全量编译命令（带 SDKROOT），预期 exit 0。
  - `SDKROOT=... bash tests/run_tests.sh`，预期所有测试通过（0 failed）。
  - 启动 UI 做页面 smoke：例如
    ```bash
    /tmp/bazel-deps-analyzer --ui --port 18099 >/tmp/bazel-deps-ui.log 2>&1 &
    server_pid=$!
    sleep 1
    curl -fsS http://127.0.0.1:18099/api/health
    curl -fsS http://127.0.0.1:18099/ | grep -q 'id="task-history-panel"'
    kill $server_pid
    ```
    （若 `/tmp/bazel-deps-analyzer` 需重新编译，使用上面全量编译命令；用唯一端口避免冲突。）
- [ ] **Step 4: Commit**
  ```bash
  git add scripts/benchmark_cache.sh scripts/benchmark_graph.sh scripts/benchmark_parser.sh scripts/benchmark_source_analyzer.sh scripts/smoke_ui.sh README.md PROGRESS.md CHANGELOG.md tests/run_tests.sh
  git commit -m "[问题修复] 统一验证脚本路径并同步修复文档"
  ```
