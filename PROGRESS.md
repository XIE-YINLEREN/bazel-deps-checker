# Progress Tracker

这份文档用于持续记录 `bazel-deps-checker` 的当前状态、下一步计划与每轮推进结果。  
后续每次继续开发时，优先更新本文件，确保可以快速接上上下文。

---

## 当前基线

- 最近一次功能收口提交：`6ce94af`  
  `[优化重构] 优化Web UI专业化体验并提升分析性能`
- 当前产品形态：
  - CLI 可运行 `cycle / unused / build-time`
  - Web UI 已具备本地工作台、异步任务、结果预览、预设、缓存管理
  - 核心性能已有缓存与多层优化
- 当前已知环境现实：
  - 本机若没有 `bazel` / `bazelisk`，build-time 与依赖分析会失败
  - Web UI 已增加 Bazel 环境探测与友好提示

---

## 当前判断

项目已经越过“从零到一”的阶段，接下来的增量价值主要来自三类工作：

1. **可控性**
   - 让用户能精确控制“分析什么”
   - 代表能力：target/package 范围过滤、分析前预检

2. **可比性**
   - 让结果可以稳定对比、复用、回溯
   - 代表能力：手动基线、命名快照、更强 compare

3. **可预期性**
   - 让用户在点击运行前就知道能不能跑、为什么快/慢、下一步做什么
   - 代表能力：环境检查、运行前提示、更细性能解释

---

## 优先级看板

### P0：当前最值得做

- [x] **分析范围过滤**
  - 目标：支持只分析指定 target / package / pattern
  - 建议接口：
    - CLI：`--target //foo/bar:all`
    - CLI：`--target //foo/...`
    - Web UI：新增“分析范围”输入框
  - 价值：
    - 降低大仓库分析成本
    - 更适合日常局部治理

- [x] **分析前预检（Preflight）**
  - 目标：在真正运行前确认环境是否可执行
  - 检查项建议：
    - Bazel 是否可执行
    - workspace 是否存在
    - `MODULE.bazel` / `WORKSPACE` 是否存在
    - 当前模式是否具备前置条件
  - 价值：
    - 降低“点了才报错”的挫败感
    - 让 UI 更像真实工程工具

- [x] **手动基线对比**
  - 目标：不只自动找最近一次成功任务，而是允许手动选择基线
  - 价值：
    - 更适合回归对比
    - 更适合团队同步和阶段性治理

### P1：高价值增强

- [x] **监听 / 自动重跑模式**
  - 适合持续治理循环依赖和 unused dependency

- [x] **统一问题清单视图**
  - 把 cycle / unused / build-time 中的重要问题转成可筛选、可排序的统一列表

- [x] **更强的 build-time 可视化**
  - phase 占比
  - top critical path
  - 本次 vs 上次的 phase delta

### P2：代码与基础能力增强

- [ ] **补全 `cc_binary -> cc_library` 目标级分析**
  - 当前在 `/Users/xie/Desktop/bazel-deps-checker/src/core/analysis/CycleDetector.cpp:218` 有显式 `@TODO`

- [x] **更细粒度 benchmark**
  - parser / graph / source-analysis 微基准

- [x] **更完整的 operator 文档**
  - 失败排查
  - 环境准备
  - 大仓库建议工作流

---

## 建议实施顺序

### Phase 1：提升“能不能用”

1. 分析前预检
2. 分析范围过滤

### Phase 2：提升“值不值得天天用”

3. 手动基线对比
4. 统一问题清单视图

### Phase 3：提升“是否适合长期维护”

5. 微基准体系
6. `cc_binary -> cc_library` 分析增强
7. 文档补齐

---

## 当前风险 / 注意事项

- Web UI 已经较复杂，继续加功能时需要避免把页面重新做回“信息堆叠”
- 结果比较、任务历史、快照导出等能力已经互相耦合，改动时要注意回归
- build-time 体验强依赖本机 Bazel 环境，不能默认假设用户已经安装
- 当前没有完整测试框架，回归验证仍主要依赖：
  - `clang++ -std=c++17 ...`
  - Web UI smoke
  - benchmark 脚本

---

## 每次继续开发时的更新规则

后续每一轮开发，建议按下面模板更新：

### 1. 更新“当前基线”

- 若已提交，写入最新 commit id 与标题
- 若未提交，写明当前工作树主题

### 2. 更新“优先级看板”

- 已完成项：从 `[ ]` 改为 `[x]`
- 正在做的项：在条目后面补一句简短进展
- 新发现的功能机会：新增到对应优先级

### 3. 新增一次“会话记录”

---

## 会话记录

### 2026-03-27

- 梳理了当前代码、README、ROADMAP、性能说明
- 明确当前阶段最值得补的能力不是“更多页面”，而是：
  - 分析范围过滤
  - 分析前预检
  - 手动基线对比
- 新增本进度文档，作为后续持续跟进入口

### 2026-03-27（继续）

- 开始实现分析前预检（Preflight）
- 已新增独立后端预检接口设计，准备把 workspace / Bazel / mode 检查结构化返回给前端
- Web UI 侧已开始接入预检面板与提交前强制预检

### 2026-03-27（Preflight 完成）

- 新增 `/api/preflight` 接口，结构化返回 `workspace / mode / Bazel` 检查结果
- Web UI 新增“运行前预检”面板，字段变化后会自动刷新
- 点击“运行分析”前会先执行预检，未通过时直接在前端阻止提交
- 已完成本地编译和接口 smoke 校验

### 2026-03-27（范围过滤完成）

- CLI 新增 `--target`，支持指定 target / package / pattern 范围
- Web UI 新增“分析范围”输入框，并接入预设、偏好记忆、任务元信息和结果 meta
- 解析层与 build-time 链路已从硬编码 `//...` 切换到可配置范围
- 缓存 key、任务记录、预检接口已纳入 `target_scope`
- 已完成本地编译和预检 smoke 校验

### 2026-03-27（继续）

- 开始实现手动基线对比
- 准备在结果区接入基线选择器，并支持“固定当前结果为基线”

### 2026-03-27（手动基线对比完成）

- 结果区已新增基线选择器，支持：
  - 自动选择最近成功任务
  - 手动选择历史任务作为基线
  - 固定当前结果为后续分析基线
- 基线选择已接入本地偏好记忆
- compare 视图与抽屉趋势会区分“手动指定”与“自动选择”
- 抽屉已新增“设为基线”快捷入口

### 2026-03-27（继续）

- 开始实现统一问题清单视图
- 计划先新增独立 `Issues` 视图，再把 `cycle / unused / build-time` 收敛成统一问题模型

### 2026-03-27（统一问题清单视图完成）

- 结果区已新增独立 `Issues` 视图
- 已把 `cycle / unused / build-time` 收敛成统一问题模型
- 支持按关键字、类型、严重度筛选
- 支持从问题清单一键回到摘要视图
- 已完成编译和页面 smoke 校验

### 2026-03-27（继续）

- 开始实现更强的 build-time 可视化
- 计划优先增强 phase 占比条、关键路径热度表达，以及 compare 中的 phase delta

### 2026-03-27（build-time 可视化完成）

- build-time 摘要页已新增 phase 占比条
- 关键路径已升级为 Top 5 热度表达
- compare 视图已补充 build-time 的 `Phase 对比` 卡片
- 已完成编译和页面 smoke 校验

### 2026-03-27（继续）

- 开始实现监听 / 自动重跑模式
- 计划同时支持：
  - 配置变化后的自动重跑
  - 工作区文件变化后的轻量监听触发

### 2026-03-27（监听 / 自动重跑模式完成）

- Web UI 已新增“自动监听并重跑”开关
- 配置变化后会触发自动重跑调度
- 新增 `/api/watch_state`，可生成工作区监听指纹
- 检测到工作区源码 / BUILD / WORKSPACE 相关文件变化后，会自动重新分析
- 自动模式状态已接入本地偏好记忆
- 已完成编译与接口 smoke 校验

---

## 下次建议直接开始的任务

**首选：更细粒度 benchmark**

原因：

- 现在产品能力已经比较完整，继续优化更适合进入“性能可量化”阶段
- 已经有缓存、范围过滤、自动重跑，适合补 parser / graph / source-analysis 微基准
- 这有助于后续继续冲性能时避免回归

完成标志建议：

- 增加 parser / graph / source-analysis 微基准入口
- 明确输出 mean / median / 样本
- 形成可长期复用的性能回归检查脚本

### 2026-05-01（安装文档与 benchmark 体系完成）

- 新增 `INSTALL.md`，覆盖 Ubuntu/macOS 依赖、直接 `clang++` 构建、Bazel 构建 fallback、CLI/Web UI 运行、验证脚本和常见失败排查
- README 新增快速安装入口，并统一示例命令使用 `/tmp/bazel-deps-analyzer` 或 Bazel 产物 `bazel-bin/bazel-deps-analyzer`
- 新增 `scripts/benchmark_parser.sh` 与 `scripts/parser_micro_benchmark.cpp`
  - 有可用 Bazel workspace 时测真实 parser/cache 路径
  - 无 Bazel 时使用 synthetic label/deps 数据，避免静默跳过 parser 热点
- 新增 `scripts/benchmark_all.sh`，统一运行 parser / graph / source-analysis / cache benchmark，并输出 `${RESULTS_DIR}/benchmark-all-summary.txt`
- 扩展 `scripts/summarize_benchmark.py`，输出 samples / median / mean / min / max / p90，并支持可选阈值与 `--fail-on-regression`
- 更新 `PERF_NOTES.md`，补充 benchmark 矩阵、推荐采样方式、冷/热路径解释和回归判断标准
