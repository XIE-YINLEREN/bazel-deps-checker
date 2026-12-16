#include "CycleDetector.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <memory>
#include <queue>
#include <sstream>
#include <string>
#include <unordered_set>
#include <string_view>

CycleDetector::CycleDetector(const DependencyGraph& graph,
                             const std::unordered_map<std::string, BazelTarget>& targets,
                             const std::string workspace_path) 
    : workspace_path_(workspace_path), graph_(graph), targets_(targets) {
    source_analyzer_ = std::make_shared<SourceAnalyzer>(targets_, workspace_path_);
    graph_.SetSourceAnalyzer(source_analyzer_.get());
}

std::vector<CycleAnalysis> CycleDetector::AnalyzeCycles() {
    // Fast-path: shared lock for cache check
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        if (cycles_cached_) {
            return cached_cycles_;
        }
    }

    // Computation outside the lock -- graph_.FindCycles() is const and thread-safe
    std::vector<CycleAnalysis> analyses;

    auto cycles = graph_.FindCycles();
    analyses.reserve(cycles.size());

    for (const auto& cycle : cycles) {
        if (!cycle.empty()) {
            analyses.push_back(ClassifyCycleCached(cycle));
        }
    }

    // Sort by cycle size
    std::sort(analyses.begin(), analyses.end(),
              [](const CycleAnalysis& a, const CycleAnalysis& b) {
                  return a.cycle.size() < b.cycle.size();
              });

    // Exclusive lock to populate cache
    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        // Double-check: another thread may have populated it
        if (cycles_cached_) {
            return cached_cycles_;
        }
        cached_cycles_ = analyses;
        cycles_cached_ = true;
        return cached_cycles_;
    }
}

std::vector<RemovableDependency> CycleDetector::AnalyzeUnusedDependencies() {
    // Fast-path: shared lock for cache check
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        if (unused_cached_) {
            return cached_unused_dependencies_;
        }
    }

    // Computation outside the lock
    auto result = graph_.FindAllUnusedDependencies();

    // Exclusive lock to populate cache
    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        // Double-check
        if (unused_cached_) {
            return cached_unused_dependencies_;
        }
        cached_unused_dependencies_ = std::move(result);
        unused_cached_ = true;
        return cached_unused_dependencies_;
    }
}

void CycleDetector::ResetSourceAnalyzerStats() const {
    if (source_analyzer_) {
        source_analyzer_->ResetRuntimeStats();
    }
}

SourceAnalyzer::RuntimeStats CycleDetector::GetSourceAnalyzerStats() const {
    if (!source_analyzer_) {
        return SourceAnalyzer::RuntimeStats{};
    }
    return source_analyzer_->GetRuntimeStats();
}

const std::vector<RemovableDependency>* CycleDetector::FindCachedDependencyResults(
    const DependencyResultCache& cache,
    const std::string& from,
    const std::string& to) const {
    const auto from_cache_it = cache.find(from);
    if (from_cache_it == cache.end()) {
        return nullptr;
    }

    const auto to_cache_it = from_cache_it->second.find(to);
    if (to_cache_it == from_cache_it->second.end()) {
        return nullptr;
    }
    return &to_cache_it->second;
}

std::vector<RemovableDependency>& CycleDetector::StoreDependencyResults(
    DependencyResultCache& cache,
    const std::string& from,
    const std::string& to,
    std::vector<RemovableDependency> results) const {
    return cache[from].insert_or_assign(to, std::move(results)).first->second;
}

const bool* CycleDetector::FindCachedBoolResult(
    const BoolEdgeCache& cache,
    const std::string& from,
    const std::string& to) const {
    const auto from_cache_it = cache.find(from);
    if (from_cache_it == cache.end()) {
        return nullptr;
    }

    const auto to_cache_it = from_cache_it->second.find(to);
    if (to_cache_it == from_cache_it->second.end()) {
        return nullptr;
    }
    return &to_cache_it->second;
}

bool CycleDetector::StoreBoolResult(
    BoolEdgeCache& cache,
    const std::string& from,
    const std::string& to,
    bool value) const {
    return cache[from].insert_or_assign(to, value).first->second;
}

bool CycleDetector::TargetExists(const std::string& target) const {
    return targets_.find(target) != targets_.end();
}

void CycleDetector::AppendHighConfidenceDependencies(
    const std::vector<RemovableDependency>& candidates,
    std::unordered_set<std::string>& seen_edges,
    std::vector<RemovableDependency>& removable_dependencies) const {
    for (RemovableDependency dep : candidates) {
        dep.confidence = CalculateConfidence(dep);
        if (dep.confidence != ConfidenceLevel::HIGH) {
            continue;
        }

        const std::string key = dep.from_target + '\n' + dep.to_target;
        if (!seen_edges.insert(key).second) {
            continue;
        }
        removable_dependencies.push_back(std::move(dep));
    }
}

void CycleDetector::AppendRemovableDependencySuggestions(CycleAnalysis& analysis) const {
    if (analysis.removable_dependencies.empty()) {
        return;
    }

    analysis.suggested_fixes.reserve(
        analysis.suggested_fixes.size() + analysis.removable_dependencies.size() + 1);
    analysis.suggested_fixes.emplace_back("可以安全删除以下依赖来打破循环:");
    for (const auto& removable : analysis.removable_dependencies) {
        std::string suggestion;
        suggestion.reserve(removable.from_target.size() + removable.to_target.size()
                           + removable.reason.size() + 16);
        suggestion = "  - " + removable.from_target + " -> " + removable.to_target;
        if (!removable.reason.empty()) {
            suggestion += " (" + removable.reason + ")";
        }
        analysis.suggested_fixes.push_back(std::move(suggestion));
    }
}

CycleAnalysis CycleDetector::ClassifyCycle(const std::vector<std::string>& cycle) const {
    CycleAnalysis analysis;
    analysis.cycle = cycle;
    analysis.cycle_type = DetermineBaseCycleType(cycle);

    // 设置额外分类标志
    analysis.contains_test_targets = ContainsTestTargets(cycle);
    analysis.contains_external_deps = ContainsExternalDeps(cycle);

    // 根据 CycleType 设定初始严重程度
    switch (analysis.cycle_type) {
        case CycleType::DIRECT_CYCLE:
            analysis.severity = CycleSeverity::CRITICAL;
            break;
        case CycleType::DIAMOND_DEPENDENCY:
            analysis.severity = CycleSeverity::MEDIUM;
            break;
        case CycleType::COMPLEX_CYCLE:
            analysis.severity = (cycle.size() > 10) ? CycleSeverity::HIGH : CycleSeverity::MEDIUM;
            break;
        case CycleType::SIMPLE_CYCLE:
            analysis.severity = CycleSeverity::LOW;
            break;
    }

    // 如果包含测试目标，降低一级严重程度
    if (analysis.contains_test_targets) {
        switch (analysis.severity) {
            case CycleSeverity::CRITICAL:
                analysis.severity = CycleSeverity::HIGH;
                break;
            case CycleSeverity::HIGH:
                analysis.severity = CycleSeverity::MEDIUM;
                break;
            case CycleSeverity::MEDIUM:
                analysis.severity = CycleSeverity::LOW;
                break;
            case CycleSeverity::LOW:
                break;
        }
    }

    // 分析可移除的依赖
    AnalyzeRemovableDependencies(analysis);

    // 添加基础建议
    AddTypeSpecificSuggestions(analysis);

    // 应用额外分类
    ApplyAdditionalClassifications(analysis);

    return analysis;
}

void CycleDetector::AnalyzeRemovableDependencies(CycleAnalysis& analysis) const {
    analysis.removable_dependencies.clear();
    analysis.removable_dependencies.reserve(analysis.cycle.size());
    std::unordered_set<std::string> seen_edges;
    seen_edges.reserve(analysis.cycle.size() * 2 + 1);

    // 分析循环中的每条边
    for (size_t i = 0; i < analysis.cycle.size(); ++i) {
        const std::string& from = analysis.cycle[i];
        const std::string& to = analysis.cycle[(i + 1) % analysis.cycle.size()];

        // 检查目标是否存在
        if (!TargetExists(from) || !TargetExists(to)) {
            continue;
        }

        AppendHighConfidenceDependencies(
            AnalyzeDependencyAtCodeLevel(from, to),
            seen_edges,
            analysis.removable_dependencies);
        AppendHighConfidenceDependencies(
            AnalyzeDependencyAtTargetLevel(from, to),
            seen_edges,
            analysis.removable_dependencies);
    }

    // 如果有可移除的依赖，添加相应的修复建议
    AppendRemovableDependencySuggestions(analysis);
}

std::vector<RemovableDependency> CycleDetector::AnalyzeDependencyAtCodeLevel(
    const std::string& from, const std::string& to) const {
    // Shared lock for cache lookup; never call SourceAnalyzer while holding it.
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        if (const auto* cached = FindCachedDependencyResults(code_level_cache_, from, to)) {
            return *cached;
        }
    }

    if (!source_analyzer_) {
        return {};
    }

    try {
        // Only do a single from-level analysis and cache results by to_target.
        auto removable_deps = source_analyzer_->GetRemovableDependencies(from);

        // Build the complete from-level entry off-cache so an exception cannot
        // leave a partially populated key behind and retries can repopulate.
        std::unordered_map<std::string, std::vector<RemovableDependency>> from_results;
        from_results.reserve(removable_deps.size() + 1);
        for (const auto& dep : removable_deps) {
            from_results[dep.to_target].push_back(dep);
        }
        from_results.emplace(to, std::vector<RemovableDependency>{});

        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        auto [from_it, inserted] = code_level_cache_.try_emplace(from, std::move(from_results));
        if (!inserted) {
            // Another call populated `from` concurrently; merge missing targets
            // without overwriting results it already stored.
            for (const auto& entry : from_results) {
                from_it->second.try_emplace(entry.first, entry.second);
            }
        }
        if (const auto* cached = FindCachedDependencyResults(code_level_cache_, from, to)) {
            return *cached;
        }
        return {};
    } catch (const std::exception& e) {
        LOG_WARN("Code-level analysis failed (" + from + " -> " + to + "): " + e.what());
    }
    return {};
}

std::vector<RemovableDependency> CycleDetector::AnalyzeDependencyAtTargetLevel(
    const std::string& from, const std::string& to) const {
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        if (const auto* cached = FindCachedDependencyResults(target_level_cache_, from, to)) {
            return *cached;
        }
    }

    std::vector<RemovableDependency> results;
    // Compute lock-free, then cache under an exclusive lock.  Must not hold
    // cache_mutex_ while calling IsCriticalDependency (it locks internally).
    const auto store_results = [&]() -> std::vector<RemovableDependency> {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        if (const auto* cached = FindCachedDependencyResults(target_level_cache_, from, to)) {
            return *cached;
        }
        return StoreDependencyResults(target_level_cache_, from, to, std::move(results));
    };

    // 检查目标是否存在
    auto from_it = targets_.find(from);
    auto to_it = targets_.find(to);
    if (from_it == targets_.end() || to_it == targets_.end()) {
        return store_results();
    }

    const auto& from_target = from_it->second;
    const auto& to_target = to_it->second;

    // 检查依赖是否真的在deps列表中
    bool dep_exists = graph_.HasDirectEdge(from, to);
    if (!dep_exists) {
        return store_results();
    }
    
    // 规则类型分析
    if (from_target.rule_type == "cc_library" && to_target.rule_type == "cc_library") {
        // 库到库的依赖，检查是否必要
        if (!IsCriticalDependency(from, to)) {
            RemovableDependency dep;
            dep.from_target = from;
            dep.to_target = to;
            dep.reason = "Target级别：存在其他依赖路径";
            results.push_back(std::move(dep));
        }
    }

    // 检查测试依赖
    if (from_target.rule_type.find("test") != std::string::npos &&
        to_target.rule_type == "cc_library") {
        // 测试目标依赖库，通常是必要的，但可以检查是否有过度依赖
        RemovableDependency dep;
        dep.from_target = from;
        dep.to_target = to;
        dep.reason = "Target级别：测试依赖可能过度";
        dep.confidence = ConfidenceLevel::MEDIUM;
        results.push_back(std::move(dep));
    }

    // 检查二进制目标依赖
    if (from_target.rule_type == "cc_binary" && to_target.rule_type == "cc_library") {
        if (source_analyzer_) {
            bool needed = source_analyzer_->IsDependencyNeeded(from, to);
            if (!needed) {
                RemovableDependency dep;
                dep.from_target = from;
                dep.to_target = to;
                dep.reason = "Target级别：cc_binary 未使用 cc_library 的头文件";
                dep.confidence = ConfidenceLevel::HIGH;
                results.push_back(std::move(dep));
            }
        } else {
            // 没有 SourceAnalyzer 时，基于依赖图判断
            if (!IsCriticalDependency(from, to)) {
                RemovableDependency dep;
                dep.from_target = from;
                dep.to_target = to;
                dep.reason = "Target级别：cc_binary 对 cc_library 存在其他依赖路径";
                dep.confidence = ConfidenceLevel::MEDIUM;
                results.push_back(std::move(dep));
            }
        }
    }
    
    return store_results();
}

ConfidenceLevel CycleDetector::CalculateConfidence(const RemovableDependency& dep) const {
    std::string reason_lower = dep.reason;
    std::transform(reason_lower.begin(), reason_lower.end(), reason_lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    // 显式给出的置信度（如源码分析结果）优先保留
    if (dep.confidence == ConfidenceLevel::HIGH) {
        return ConfidenceLevel::HIGH;
    }

    // 根据证据数量和分析层面计算置信度
    if (reason_lower.find("headers") != std::string::npos) {
        return ConfidenceLevel::HIGH;
    }

    // Target级别分析通常置信度较低
    if (reason_lower.find("target") != std::string::npos ||
        dep.confidence == ConfidenceLevel::MEDIUM) {
        return ConfidenceLevel::MEDIUM;
    }

    return ConfidenceLevel::LOW;
}

bool CycleDetector::IsTestLikeTarget(const BazelTarget& target) const {
    return target.rule_type.find("test") != std::string::npos ||
           target.name.find("_test") != std::string::npos ||
           target.name.find("test_") != std::string::npos;
}

size_t CycleDetector::CountReachableCycleNodes(
    const std::string& node,
    const std::vector<std::string>& cycle) const {
    size_t reachable_count = 0;
    for (const auto& other : cycle) {
        if (node != other && graph_.HasTransitiveDependency(node, other)) {
            ++reachable_count;
        }
    }
    return reachable_count;
}

bool CycleDetector::IsCriticalDependency(const std::string& from, const std::string& to) const {
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        if (const auto* cached = FindCachedBoolResult(critical_dependency_cache_, from, to)) {
            return *cached;
        }
    }

    // 获取from的所有依赖（除了to）
    const auto& deps = graph_.GetDirectDependencies(from);
    bool is_critical = true;
    if (!deps.empty()) {
        // 如果to只能通过直接依赖到达，那么这个依赖可能是关键的
        bool has_alternative_path = false;
        for (const auto& dep : deps) {
            if (dep != to) {
                if (graph_.HasTransitiveDependency(dep, to)) {
                    has_alternative_path = true;
                    break;
                }
            }
        }
        is_critical = !has_alternative_path;
    }

    std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
    if (const auto* cached = FindCachedBoolResult(critical_dependency_cache_, from, to)) {
        return *cached;
    }
    return StoreBoolResult(critical_dependency_cache_, from, to, is_critical);
}

CycleType CycleDetector::DetermineBaseCycleType(const std::vector<std::string>& cycle) const {
    if (IsDirectCycle(cycle)) {
        return CycleType::DIRECT_CYCLE;
    }

    if (IsDiamondDependency(cycle)) {
        return CycleType::DIAMOND_DEPENDENCY;
    }

    if (cycle.size() > 3) {
        return CycleType::COMPLEX_CYCLE;
    }

    return CycleType::SIMPLE_CYCLE;
}

void CycleDetector::ApplyAdditionalClassifications(CycleAnalysis& analysis) const {
    if (analysis.contains_test_targets) {
        analysis.suggested_fixes.emplace_back("将测试依赖移到testonly目标");
        analysis.suggested_fixes.emplace_back("使用测试桩(stub)代替直接依赖");
    }

    // 如果循环包含外部依赖，提升一级严重程度
    if (analysis.contains_external_deps) {
        analysis.suggested_fixes.emplace_back("检查外部依赖版本兼容性");
        analysis.suggested_fixes.emplace_back("考虑使用不同的外部依赖版本");

        switch (analysis.severity) {
            case CycleSeverity::LOW:
                analysis.severity = CycleSeverity::MEDIUM;
                break;
            case CycleSeverity::MEDIUM:
                analysis.severity = CycleSeverity::HIGH;
                break;
            case CycleSeverity::HIGH:
                analysis.severity = CycleSeverity::CRITICAL;
                break;
            case CycleSeverity::CRITICAL:
                break;
        }
    }

    // 如果所有可移除依赖都是 HIGH 置信度，说明容易修复，降低一级严重程度
    if (!analysis.removable_dependencies.empty()) {
        const bool all_high_confidence = std::all_of(
            analysis.removable_dependencies.begin(),
            analysis.removable_dependencies.end(),
            [](const RemovableDependency& dep) {
                return dep.confidence == ConfidenceLevel::HIGH;
            });

        if (all_high_confidence) {
            switch (analysis.severity) {
                case CycleSeverity::CRITICAL:
                    analysis.severity = CycleSeverity::HIGH;
                    break;
                case CycleSeverity::HIGH:
                    analysis.severity = CycleSeverity::MEDIUM;
                    break;
                case CycleSeverity::MEDIUM:
                    analysis.severity = CycleSeverity::LOW;
                    break;
                case CycleSeverity::LOW:
                    break;
            }
        }
    }
}

bool CycleDetector::IsDirectCycle(const std::vector<std::string>& cycle) const {
    if (cycle.size() == 1) {
        return graph_.HasDirectEdge(cycle[0], cycle[0]);
    }
    if (cycle.size() != 2) return false;
    
    const auto& a = cycle[0];
    const auto& b = cycle[1];

    return graph_.HasDirectEdge(a, b) && graph_.HasDirectEdge(b, a);
}

bool CycleDetector::IsDiamondDependency(const std::vector<std::string>& cycle) const {
    if (cycle.size() < 4) return false;
    
    // 检查是否存在多个路径到达同一个节点
    for (const auto& node : cycle) {
        // 如果某个节点能到达多个循环中的其他节点，可能是汇聚点
        if (CountReachableCycleNodes(node, cycle) >= 2) {
            return true;
        }
    }
    
    return false;
}

std::string CycleDetector::ExtractCommonInterface(const std::vector<std::string>& targets) const {
    if (targets.empty()) return "";

    // 找出共同路径前缀
    const std::string& first_target = targets[0];
    size_t last_slash = first_target.find_last_of('/');

    if (last_slash == std::string::npos)
        return "//common:interface";

    std::string base_path = first_target.substr(0, last_slash);
    size_t last_colon = base_path.find_last_of(':');

    std::string package_name = (last_colon != std::string::npos)
        ? base_path.substr(last_colon + 1)
        : base_path;

    if (package_name.empty()) {
        return "//common:interface";
    }

    std::string result;
    result.reserve(base_path.size() + package_name.size() + 12);
    result = base_path + ":" + package_name + "_interface";
    return result;
}

bool CycleDetector::ContainsTestTargets(const std::vector<std::string>& cycle) const {
    return std::any_of(cycle.begin(), cycle.end(), [this](const std::string& target) {
        auto it = targets_.find(target);
        if (it != targets_.end()) {
            return IsTestLikeTarget(it->second);
        }
        return false;
    });
}

bool CycleDetector::ContainsExternalDeps(const std::vector<std::string>& cycle) const {
    return std::any_of(cycle.begin(), cycle.end(), [](const std::string& target) {
        return target.find('@') != std::string::npos;
    });
}

std::string CycleDetector::CycleTypeToString(CycleType type) const {
    switch (type) {
        case CycleType::DIRECT_CYCLE:       return std::string{"DIRECT_CYCLE"};
        case CycleType::DIAMOND_DEPENDENCY:  return std::string{"DIAMOND_DEPENDENCY"};
        case CycleType::COMPLEX_CYCLE:       return std::string{"COMPLEX_CYCLE"};
        case CycleType::SIMPLE_CYCLE:        return std::string{"SIMPLE_CYCLE"};
        default:                             return std::string{"UNKNOWN"};
    }
}

const std::vector<std::string>& CycleDetector::GetTypeSpecificSuggestions(CycleType type) const {
    static const std::vector<std::string> direct_cycle_suggestions = {
        "提取公共接口到新库",
        "使用前向声明减少头文件依赖",
        "重构代码消除双向依赖",
    };
    static const std::vector<std::string> diamond_dependency_suggestions = {
        "引入接口层抽象",
        "使用依赖倒置原则",
        "提取公共基础库",
    };
    static const std::vector<std::string> complex_cycle_suggestions = {
        "分析依赖关系，识别核心问题节点",
        "考虑模块重构",
        "引入中介者模式",
    };
    static const std::vector<std::string> simple_cycle_suggestions = {
        "检查依赖声明是否正确",
        "移除不必要的依赖",
        "重新组织代码结构",
    };
    static const std::vector<std::string> default_suggestions = {
        "检查依赖关系",
    };

    switch (type) {
        case CycleType::DIRECT_CYCLE:
            return direct_cycle_suggestions;
        case CycleType::DIAMOND_DEPENDENCY:
            return diamond_dependency_suggestions;
        case CycleType::COMPLEX_CYCLE:
            return complex_cycle_suggestions;
        case CycleType::SIMPLE_CYCLE:
            return simple_cycle_suggestions;
        default:
            return default_suggestions;
    }
}

void CycleDetector::AddTypeSpecificSuggestions(CycleAnalysis& analysis) const {
    analysis.suggested_fixes = GetTypeSpecificSuggestions(analysis.cycle_type);
}

CycleStatistics CycleDetector::GetCycleStatistics() const {
    CycleStatistics stats;

    // Ensure cycles are analyzed (uses the thread-safe AnalyzeCycles())
    const_cast<CycleDetector*>(this)->AnalyzeCycles();

    // Read cached results under shared lock
    std::vector<CycleAnalysis> cycles_copy;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        cycles_copy = cached_cycles_;
    }

    stats.total_cycles = cycles_copy.size();

    std::unordered_set<std::string> involved_nodes;
    for (const auto& analysis : cycles_copy) {
        // 按类型计数
        switch (analysis.cycle_type) {
            case CycleType::DIRECT_CYCLE:
                ++stats.direct_cycles;
                break;
            case CycleType::DIAMOND_DEPENDENCY:
                ++stats.diamond_dependencies;
                break;
            case CycleType::COMPLEX_CYCLE:
                ++stats.complex_cycles;
                break;
            case CycleType::SIMPLE_CYCLE:
                ++stats.simple_cycles;
                break;
        }

        // 按严重程度计数
        switch (analysis.severity) {
            case CycleSeverity::CRITICAL:
                ++stats.critical_cycles;
                break;
            case CycleSeverity::HIGH:
                ++stats.high_severity_cycles;
                break;
            case CycleSeverity::MEDIUM:
                ++stats.medium_severity_cycles;
                break;
            case CycleSeverity::LOW:
                ++stats.low_severity_cycles;
                break;
        }

        // 统计涉及的节点数
        for (const auto& node : analysis.cycle) {
            involved_nodes.insert(node);
        }
    }

    stats.nodes_involved_in_cycles = involved_nodes.size();
    return stats;
}

// ---------------------------------------------------------------------------
// 1. Cycle classification cache
// ---------------------------------------------------------------------------

std::string CycleDetector::ComputeCycleSignature(const std::vector<std::string>& cycle) const {
    if (cycle.empty()) return "";

    // Sort target names to produce a canonical, rotation-independent signature.
    std::vector<std::string> sorted = cycle;
    std::sort(sorted.begin(), sorted.end());

    std::string sig;
    sig.reserve(sorted.size() * 64);
    for (size_t i = 0; i < sorted.size(); ++i) {
        if (i > 0) sig.push_back('|');
        sig.append(sorted[i]);
    }
    return sig;
}

CycleAnalysis CycleDetector::ClassifyCycleCached(const std::vector<std::string>& cycle) const {
    std::string sig = ComputeCycleSignature(cycle);

    // Fast-path: shared lock for classification cache lookup
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto it = classification_cache_.find(sig);
        if (it != classification_cache_.end()) {
            return it->second;
        }
    }

    // Computation outside the lock -- ClassifyCycle may call AnalyzeRemovableDependencies
    // which lazily populates the edge caches under their own cache_mutex_ locks.
    CycleAnalysis result = ClassifyCycle(cycle);

    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        // Double-check: another thread may have classified this cycle
        auto existing = classification_cache_.find(sig);
        if (existing != classification_cache_.end()) {
            return existing->second;
        }
        classification_cache_.emplace(std::move(sig), result);
    }
    return result;
}

// ---------------------------------------------------------------------------
// 2. BUILD file edit suggestions
// ---------------------------------------------------------------------------

std::vector<BuildFileEdit> CycleDetector::GenerateBuildFileEdits(const CycleAnalysis& cycle) const {
    std::vector<BuildFileEdit> edits;
    edits.reserve(cycle.removable_dependencies.size());

    for (const auto& dep : cycle.removable_dependencies) {
        BuildFileEdit edit;

        // Derive BUILD file path from the "from" target's package path.
        auto target_it = targets_.find(dep.from_target);
        if (target_it == targets_.end()) continue;

        const auto& from_target = target_it->second;
        edit.build_file_path = workspace_path_ + "/" + from_target.path + "/BUILD";

        // Original dep line in BUILD file (approximate representation).
        edit.original_line = "    deps = [..., \"" + dep.to_target + "\", ...],";

        // Suggested line with the dependency removed.
        edit.suggested_line = "    deps = [...],  # removed \"" + dep.to_target + "\"";

        edit.explanation = "Remove dependency " + dep.from_target + " -> " + dep.to_target;
        if (!dep.reason.empty()) {
            edit.explanation += ": " + dep.reason;
        }

        edits.push_back(std::move(edit));
    }

    // Also generate suggestions for interface extraction if no removable deps found.
    if (edits.empty() && cycle.cycle.size() >= 2) {
        std::string interface_target = ExtractCommonInterface(cycle.cycle);

        // Suggest adding a new interface target in the common package.
        auto target_it = targets_.find(cycle.cycle[0]);
        if (target_it != targets_.end()) {
            BuildFileEdit edit;
            edit.build_file_path = workspace_path_ + "/" + target_it->second.path + "/BUILD";
            edit.original_line = "# (no existing line - insert new target)";
            edit.suggested_line =
                "cc_library(\n"
                "    name = \"" + interface_target.substr(interface_target.find_last_of(':') + 1) + "\",\n"
                "    hdrs = [\"interface.h\"],\n"
                "    visibility = [\"//visibility:public\"],\n"
                ")";
            edit.explanation =
                "Extract a shared interface library (" + interface_target +
                ") to break the cycle. Move common declarations there "
                "and have all cycle members depend on it instead of each other.";
            edits.push_back(std::move(edit));
        }
    }

    return edits;
}

// ---------------------------------------------------------------------------
// 3. Cycle risk scoring
// ---------------------------------------------------------------------------

bool CycleDetector::IsOnCriticalBuildPath(const std::string& target) const {
    std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
    if (!critical_path_computed_) {
        // Compute the set of targets on the critical build path.
        // These are targets with the deepest dependency chains (highest fan-in),
        // meaning they are transitively depended upon by the most other targets.
        critical_path_targets_.clear();

        // Targets depended upon by many others are on the critical path.
        for (const auto& [name, t] : targets_) {
            int depth = graph_.GetDependencyDepth(name);
            // Targets at depth 0 are leaf targets depended upon by everything above.
            // We consider targets at low depth (0-1) as critical if they have
            // many reverse dependents.
            (void)t;  // suppress unused warning
            if (depth == 0) {
                const auto& reverse_deps = graph_.GetReverseDependencies(name);
                if (reverse_deps.size() >= 3) {
                    critical_path_targets_.insert(name);
                }
            }
        }
        critical_path_computed_ = true;
    }
    return critical_path_targets_.count(target) > 0;
}

double CycleDetector::ComputeMaintenanceImpact(const CycleAnalysis& cycle) const {
    // Maintenance impact increases with:
    //  - Longer cycles (harder to understand)
    //  - External deps (harder to modify)
    //  - Presence of test targets in the cycle (indicates mixing test and prod code)
    double impact = 0.0;

    // Cycle length factor: 2-node cycle = 0.2, scales up to 1.0 for 10+ nodes.
    double length_factor = std::min(1.0, cycle.cycle.size() / 10.0);
    impact += length_factor * 0.4;

    // External deps add 0.2 per external target.
    size_t external_count = 0;
    for (const auto& t : cycle.cycle) {
        if (t.find('@') != std::string::npos) {
            ++external_count;
        }
    }
    impact += std::min(0.3, static_cast<double>(external_count) * 0.1);

    // Test targets mixed with production targets indicates poor separation.
    if (cycle.contains_test_targets) {
        bool has_non_test = false;
        for (const auto& t : cycle.cycle) {
            auto it = targets_.find(t);
            if (it != targets_.end() && !IsTestLikeTarget(it->second)) {
                has_non_test = true;
                break;
            }
        }
        if (has_non_test) {
            impact += 0.15;
        }
    }

    // Critical build path adds 0.15.
    bool on_critical = false;
    for (const auto& t : cycle.cycle) {
        if (IsOnCriticalBuildPath(t)) {
            on_critical = true;
            break;
        }
    }
    if (on_critical) {
        impact += 0.15;
    }

    return std::min(1.0, impact);
}

CycleRiskScore CycleDetector::ComputeCycleRiskScore(const CycleAnalysis& cycle) const {
    CycleRiskScore score;

    // Factor 1: Cycle length risk (0.0-0.3).
    // Longer cycles are harder to break and affect more targets.
    double length_risk = 0.0;
    if (cycle.cycle.size() == 2) {
        length_risk = 0.15;  // Direct cycle: concerning but simple.
    } else if (cycle.cycle.size() <= 4) {
        length_risk = 0.20;
    } else if (cycle.cycle.size() <= 8) {
        length_risk = 0.25;
    } else {
        length_risk = 0.30;
    }

    // Factor 2: Targets affected (0.0-0.25).
    // Count unique targets involved across all removable dependencies.
    std::unordered_set<std::string> affected_targets;
    for (const auto& dep : cycle.removable_dependencies) {
        affected_targets.insert(dep.from_target);
        affected_targets.insert(dep.to_target);
    }
    // Also count cycle members themselves.
    for (const auto& t : cycle.cycle) {
        affected_targets.insert(t);
    }
    double affected_risk = std::min(0.25, affected_targets.size() * 0.05);

    // Factor 3: Critical build path (0.0-0.25).
    double critical_risk = 0.0;
    for (const auto& t : cycle.cycle) {
        if (IsOnCriticalBuildPath(t)) {
            critical_risk = 0.25;
            break;
        }
    }

    // Factor 4: Test targets involved (0.0-0.2).
    // Cycles involving test targets are slightly less risky for production but
    // indicate test hygiene problems.
    double test_factor = cycle.contains_test_targets ? 0.1 : 0.0;

    // Factor 5: External deps (0.0-0.15).
    double external_factor = cycle.contains_external_deps ? 0.15 : 0.0;

    score.overall_risk = std::min(1.0, length_risk + affected_risk + critical_risk + test_factor + external_factor);

    // Build time impact: estimate percentage increase.
    // Base: each cycle node potentially forces serial rather than parallel builds.
    // Direct cycles force full serialization; complex cycles have partial overlap.
    double base_build_impact = static_cast<double>(cycle.cycle.size()) * 5.0;
    if (cycle.cycle_type == CycleType::DIRECT_CYCLE) {
        base_build_impact *= 1.5;  // Direct cycles force full serialization.
    }
    if (critical_risk > 0.0) {
        base_build_impact *= 2.0;  // Critical path amplification.
    }
    if (cycle.contains_test_targets) {
        base_build_impact *= 0.7;  // Test cycles have less build-time impact.
    }
    score.build_time_impact = std::min(100.0, base_build_impact);

    // Maintenance impact: separate computation.
    score.maintenance_impact = ComputeMaintenanceImpact(cycle);

    // Generate explanation.
    std::ostringstream oss;
    oss << "Cycle of " << cycle.cycle.size() << " targets";
    oss << " (type=" << cycle.cycle_type << ", severity=" << cycle.severity << ")";
    oss << ": overall_risk=" << std::fixed << std::setprecision(2) << score.overall_risk;
    oss << ", build_time_impact=" << std::setprecision(1) << score.build_time_impact << "%";
    oss << ", maintenance_impact=" << std::setprecision(2) << score.maintenance_impact;
    if (critical_risk > 0.0) {
        oss << " [on critical build path]";
    }
    if (cycle.contains_external_deps) {
        oss << " [involves external deps]";
    }
    score.risk_explanation = oss.str();

    return score;
}

// ---------------------------------------------------------------------------
// 4. Dependency layer analysis
// ---------------------------------------------------------------------------

std::vector<std::vector<std::string>> CycleDetector::ComputeDependencyLayers() const {
    // Kahn's algorithm over the dependency direction: layer 0 contains targets
    // with no in-target dependencies (leaves), and each dependant is placed one
    // layer above the deepest of its dependencies.

    // Collect all target names from the graph.
    const size_t n = targets_.size();
    if (n == 0) return {};

    // remaining_deps[name]: number of direct dependencies of name that are in targets_.
    // reverse_map[dep]: targets in targets_ that directly depend on dep.
    std::unordered_map<std::string, int> remaining_deps;
    std::unordered_map<std::string, std::vector<std::string>> reverse_map;
    remaining_deps.reserve(n);
    reverse_map.reserve(n);

    for (const auto& [name, target] : targets_) {
        (void)target;
        remaining_deps.emplace(name, 0);
        reverse_map.emplace(name, std::vector<std::string>{});
    }

    for (const auto& [name, target] : targets_) {
        (void)target;
        const auto& deps = graph_.GetDirectDependencies(name);
        for (const auto& dep : deps) {
            if (remaining_deps.count(dep)) {
                ++remaining_deps[name];
                reverse_map[dep].push_back(name);
            }
        }
    }

    std::queue<std::string> queue;
    std::unordered_map<std::string, int> level;
    level.reserve(n);
    int max_level = 0;

    for (const auto& [name, deg] : remaining_deps) {
        if (deg == 0) {
            level[name] = 0;
            queue.push(name);
        }
    }

    while (!queue.empty()) {
        std::string dep = std::move(queue.front());
        queue.pop();

        for (const auto& dependent : reverse_map[dep]) {
            --remaining_deps[dependent];
            if (remaining_deps[dependent] != 0) {
                continue;
            }

            // All direct dependencies of dependent have been processed.
            int dependent_level = 0;
            const auto& dep_deps = graph_.GetDirectDependencies(dependent);
            for (const auto& d : dep_deps) {
                const auto it = level.find(d);
                if (it != level.end()) {
                    dependent_level = std::max(dependent_level, it->second + 1);
                }
            }
            level[dependent] = dependent_level;
            if (dependent_level > max_level) {
                max_level = dependent_level;
            }
            queue.push(dependent);
        }
    }

    // Handle nodes that are in cycles (never reached by Kahn's): they have
    // non-zero in-degree remaining. Assign them to the deepest layer + 1.
    for (const auto& [name, deg] : remaining_deps) {
        if (deg > 0 && !level.count(name)) {
            level[name] = max_level + 1;
        }
    }

    // Group targets into layers.
    std::vector<std::vector<std::string>> layers(max_level + 2);
    for (const auto& [name, lvl] : level) {
        if (lvl >= 0 && static_cast<size_t>(lvl) < layers.size()) {
            layers[lvl].push_back(name);
        }
    }

    // Remove empty layers from the tail.
    while (!layers.empty() && layers.back().empty()) {
        layers.pop_back();
    }

    // Sort each layer for deterministic output.
    for (auto& layer : layers) {
        std::sort(layer.begin(), layer.end());
    }

    return layers;
}

// ---------------------------------------------------------------------------
// 5. Historical cycle tracking
// ---------------------------------------------------------------------------

namespace {

// Compute a canonical signature for a cycle to enable cross-run comparison.
// This must be consistent with CycleDetector::ComputeCycleSignature.
std::string CycleSignatureForDiff(const std::vector<std::string>& cycle) {
    if (cycle.empty()) return "";
    std::vector<std::string> sorted = cycle;
    std::sort(sorted.begin(), sorted.end());
    std::string sig;
    sig.reserve(sorted.size() * 64);
    for (size_t i = 0; i < sorted.size(); ++i) {
        if (i > 0) sig.push_back('|');
        sig.append(sorted[i]);
    }
    return sig;
}

}  // anonymous namespace

CycleDiff CycleDetector::CompareWithPrevious(const std::vector<CycleAnalysis>& previous) const {
    CycleDiff diff;

    // Ensure current cycles are computed.
    const_cast<CycleDetector*>(this)->AnalyzeCycles();

    // Snapshot cached cycles under a shared lock; rest of the work uses the copy.
    std::vector<CycleAnalysis> current_cycles;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        current_cycles = cached_cycles_;
    }

    // Build signature sets for fast lookup.
    std::unordered_set<std::string> current_sigs;
    current_sigs.reserve(current_cycles.size());
    for (const auto& ca : current_cycles) {
        current_sigs.insert(CycleSignatureForDiff(ca.cycle));
    }

    std::unordered_set<std::string> previous_sigs;
    previous_sigs.reserve(previous.size());
    for (const auto& ca : previous) {
        previous_sigs.insert(CycleSignatureForDiff(ca.cycle));
    }

    // New cycles: in current but not in previous.
    for (const auto& ca : current_cycles) {
        std::string sig = CycleSignatureForDiff(ca.cycle);
        if (!previous_sigs.count(sig)) {
            diff.new_cycles.push_back(ca);
        }
    }

    // Resolved cycles: in previous but not in current.
    for (const auto& ca : previous) {
        std::string sig = CycleSignatureForDiff(ca.cycle);
        if (!current_sigs.count(sig)) {
            diff.resolved_cycles.push_back(ca);
        }
    }

    // Persistent cycles: in both.
    for (const auto& ca : current_cycles) {
        std::string sig = CycleSignatureForDiff(ca.cycle);
        if (previous_sigs.count(sig)) {
            diff.persistent_cycles.push_back(ca);
        }
    }

    return diff;
}

// ---------------------------------------------------------------------------
// 6. Automatic cycle breaker suggestion
// ---------------------------------------------------------------------------

std::string CycleDetector::SuggestCycleBreaker(const std::vector<CycleAnalysis>& cycles) const {
    if (cycles.empty()) return "";

    // Count how many cycles each edge (from -> to) participates in.
    // The edge that appears in the most cycles is the "weakest link":
    // removing it breaks the most cycles at once.
    struct EdgeInfo {
        std::string from;
        std::string to;
        size_t cycle_count{0};
        double total_confidence_score{0.0};
        bool is_removable{false};
    };

    // Key: "from\nto" -> EdgeInfo
    std::unordered_map<std::string, EdgeInfo> edge_map;

    for (const auto& ca : cycles) {
        // Collect edges in this cycle.
        std::unordered_set<std::string> cycle_edges;
        for (size_t i = 0; i < ca.cycle.size(); ++i) {
            const std::string& from = ca.cycle[i];
            const std::string& to = ca.cycle[(i + 1) % ca.cycle.size()];
            std::string key = from + '\n' + to;
            cycle_edges.insert(std::move(key));
        }

        for (const auto& key : cycle_edges) {
            auto& info = edge_map[key];
            if (info.cycle_count == 0) {
                // Parse key.
                auto nl_pos = key.find('\n');
                info.from = key.substr(0, nl_pos);
                info.to = key.substr(nl_pos + 1);
            }
            ++info.cycle_count;
        }

        // Mark removable edges and accumulate confidence.
        for (const auto& dep : ca.removable_dependencies) {
            std::string key = dep.from_target + '\n' + dep.to_target;
            auto it = edge_map.find(key);
            if (it != edge_map.end()) {
                it->second.is_removable = true;
                double conf_value = (dep.confidence == ConfidenceLevel::HIGH) ? 1.0
                                  : (dep.confidence == ConfidenceLevel::MEDIUM) ? 0.6
                                  : 0.3;
                it->second.total_confidence_score += conf_value;
            }
        }
    }

    // Score each edge: prioritize removable edges that break the most cycles.
    // For non-removable edges, assign a penalty.
    const EdgeInfo* best_edge = nullptr;
    double best_score = -1.0;

    for (const auto& [key, info] : edge_map) {
        if (info.cycle_count == 0) continue;

        double score = static_cast<double>(info.cycle_count);
        if (info.is_removable) {
            // Boost by average confidence.
            double avg_conf = info.total_confidence_score / static_cast<double>(info.cycle_count);
            score += avg_conf * 10.0;  // Strong bonus for being removable.
        } else {
            score *= 0.3;  // Penalty: removing non-removable edge is risky.
        }

        if (score > best_score) {
            best_score = score;
            best_edge = &info;
        }
    }

    if (!best_edge) return "";

    std::ostringstream oss;
    oss << "Suggested cycle breaker: remove dependency \""
        << best_edge->from << " -> " << best_edge->to << "\"\n"
        << "  This edge participates in " << best_edge->cycle_count
        << " cycle(s) and is "
        << (best_edge->is_removable ? "safe to remove" : "not confirmed removable")
        << ".\n"
        << "  Removing it would break "
        << best_edge->cycle_count << " of " << cycles.size() << " detected cycle(s).";

    if (best_edge->is_removable) {
        oss << "\n  Confidence: HIGH (source analysis confirms this dependency is unused)";
    }

    return oss.str();
}
