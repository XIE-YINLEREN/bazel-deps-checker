#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <mutex>
#include <shared_mutex>

#include "graph/DependencyGraph.h"
#include "analysis/SourceAnalyzer.h"

// 循环类型枚举
enum class CycleType {
    DIRECT_CYCLE,        // 直接循环（双向依赖）
    DIAMOND_DEPENDENCY,  // 菱形依赖
    COMPLEX_CYCLE,       // 复杂循环（大于3个节点）
    SIMPLE_CYCLE         // 简单循环（2-3个节点）
};

// 循环严重程度枚举
enum class CycleSeverity {
    LOW,       // 可忽略的循环（如测试目标间）
    MEDIUM,    // 需要关注的循环（如菱形依赖）
    HIGH,      // 严重的循环（如直接双向依赖）
    CRITICAL   // 关键循环（影响核心构建路径）
};

// 循环分析结果
struct CycleAnalysis {
    std::vector<std::string> cycle;            // 循环路径
    CycleType cycle_type;                      // 循环类型
    CycleSeverity severity{CycleSeverity::MEDIUM};  // 循环严重程度
    bool contains_test_targets;                // 是否包含测试目标
    bool contains_external_deps;               // 是否包含外部依赖
    std::vector<RemovableDependency> removable_dependencies;  // 可移除的依赖
    std::vector<std::string> suggested_fixes;  // 建议的修复方案
};

// 循环统计信息
struct CycleStatistics {
    size_t total_cycles{0};
    size_t direct_cycles{0};
    size_t diamond_dependencies{0};
    size_t complex_cycles{0};
    size_t simple_cycles{0};
    size_t critical_cycles{0};
    size_t high_severity_cycles{0};
    size_t medium_severity_cycles{0};
    size_t low_severity_cycles{0};
    size_t nodes_involved_in_cycles{0};
};

// BUILD file edit suggestion
struct BuildFileEdit {
    std::string build_file_path;
    std::string original_line;
    std::string suggested_line;
    std::string explanation;
};

// Cycle risk scoring
struct CycleRiskScore {
    double overall_risk{0.0};           // 0.0-1.0
    double build_time_impact{0.0};      // estimated build time increase %
    double maintenance_impact{0.0};     // code maintainability score
    std::string risk_explanation;
};

// Historical cycle diff
struct CycleDiff {
    std::vector<CycleAnalysis> new_cycles;
    std::vector<CycleAnalysis> resolved_cycles;
    std::vector<CycleAnalysis> persistent_cycles;
};

inline std::ostream& operator<<(std::ostream& os, CycleType type) {
    switch (type) {
        case CycleType::DIRECT_CYCLE:
            os << "DIRECT_CYCLE";
            break;
        case CycleType::DIAMOND_DEPENDENCY:
            os << "DIAMOND_DEPENDENCY";
            break;
        case CycleType::COMPLEX_CYCLE:
            os << "COMPLEX_CYCLE";
            break;
        case CycleType::SIMPLE_CYCLE:
            os << "SIMPLE_CYCLE";
            break;
        default:
            os << "UNKNOWN";
            break;
    }
    return os;
}

inline std::ostream& operator<<(std::ostream& os, CycleSeverity severity) {
    switch (severity) {
        case CycleSeverity::LOW:
            os << "LOW";
            break;
        case CycleSeverity::MEDIUM:
            os << "MEDIUM";
            break;
        case CycleSeverity::HIGH:
            os << "HIGH";
            break;
        case CycleSeverity::CRITICAL:
            os << "CRITICAL";
            break;
        default:
            os << "UNKNOWN";
            break;
    }
    return os;
}

// 辅助函数：将 CycleSeverity 转换为字符串
[[nodiscard]] inline std::string CycleSeverityToString(CycleSeverity severity) {
    switch (severity) {
        case CycleSeverity::LOW:      return "LOW";
        case CycleSeverity::MEDIUM:   return "MEDIUM";
        case CycleSeverity::HIGH:     return "HIGH";
        case CycleSeverity::CRITICAL: return "CRITICAL";
        default:                      return "UNKNOWN";
    }
}

class CycleDetector {
public:
    // 构造函数，接受依赖图和目标映射
    CycleDetector(const DependencyGraph& graph, const std::unordered_map<std::string, BazelTarget>& targets, const std::string workspace_path);
    
    // 分析所有循环依赖
    [[nodiscard]] std::vector<CycleAnalysis> AnalyzeCycles();

    // 分析未使用依赖
    [[nodiscard]] std::vector<RemovableDependency> AnalyzeUnusedDependencies();

    void ResetSourceAnalyzerStats() const;
    [[nodiscard]] SourceAnalyzer::RuntimeStats GetSourceAnalyzerStats() const;

    // 获取循环统计信息
    [[nodiscard]] CycleStatistics GetCycleStatistics() const;

    // 生成 BUILD 文件编辑建议
    [[nodiscard]] std::vector<BuildFileEdit> GenerateBuildFileEdits(const CycleAnalysis& cycle) const;

    // 计算循环风险评分
    [[nodiscard]] CycleRiskScore ComputeCycleRiskScore(const CycleAnalysis& cycle) const;

    // 计算依赖分层：按依赖深度将目标分组，同一层内无相互依赖
    [[nodiscard]] std::vector<std::vector<std::string>> ComputeDependencyLayers() const;

    // 与上一轮循环分析结果做对比
    [[nodiscard]] CycleDiff CompareWithPrevious(const std::vector<CycleAnalysis>& previous) const;

    // 自动建议循环断点（找出移除后能打破最多循环的依赖边）
    [[nodiscard]] std::string SuggestCycleBreaker(const std::vector<CycleAnalysis>& cycles) const;

private:
    using DependencyResultCache =
        std::unordered_map<std::string, std::unordered_map<std::string, std::vector<RemovableDependency>>>;
    using BoolEdgeCache =
        std::unordered_map<std::string, std::unordered_map<std::string, bool>>;

    [[nodiscard]] const std::vector<RemovableDependency>* FindCachedDependencyResults(
        const DependencyResultCache& cache,
        const std::string& from,
        const std::string& to) const;
    std::vector<RemovableDependency>& StoreDependencyResults(
        DependencyResultCache& cache,
        const std::string& from,
        const std::string& to,
        std::vector<RemovableDependency> results) const;
    [[nodiscard]] const bool* FindCachedBoolResult(
        const BoolEdgeCache& cache,
        const std::string& from,
        const std::string& to) const;
    bool StoreBoolResult(
        BoolEdgeCache& cache,
        const std::string& from,
        const std::string& to,
        bool value) const;
    [[nodiscard]] bool TargetExists(const std::string& target) const;
    void AppendHighConfidenceDependencies(
        const std::vector<RemovableDependency>& candidates,
        std::unordered_set<std::string>& seen_edges,
        std::vector<RemovableDependency>& removable_dependencies) const;
    void AppendRemovableDependencySuggestions(CycleAnalysis& analysis) const;

    // 分类单个循环
    [[nodiscard]] CycleAnalysis ClassifyCycle(const std::vector<std::string>& cycle) const;
    
    // 分析循环中的可移除依赖
    void AnalyzeRemovableDependencies(CycleAnalysis& analysis) const;
    
    [[nodiscard]] std::vector<RemovableDependency> AnalyzeDependencyAtCodeLevel(const std::string& from, const std::string& to) const;
    [[nodiscard]] std::vector<RemovableDependency> AnalyzeDependencyAtTargetLevel(const std::string& from, const std::string& to) const;
    [[nodiscard]] ConfidenceLevel CalculateConfidence(const RemovableDependency& dep) const;
    [[nodiscard]] bool IsTestLikeTarget(const BazelTarget& target) const;
    size_t CountReachableCycleNodes(
        const std::string& node,
        const std::vector<std::string>& cycle) const;
    
    [[nodiscard]] bool IsCriticalDependency(const std::string& from, const std::string& to) const;
    [[nodiscard]] CycleType DetermineBaseCycleType(const std::vector<std::string>& cycle) const;
    [[nodiscard]] bool IsDirectCycle(const std::vector<std::string>& cycle) const;
    [[nodiscard]] bool IsDiamondDependency(const std::vector<std::string>& cycle) const;
    [[nodiscard]] bool ContainsTestTargets(const std::vector<std::string>& cycle) const;
    [[nodiscard]] bool ContainsExternalDeps(const std::vector<std::string>& cycle) const;
    
    // 应用额外的分类建议
    void ApplyAdditionalClassifications(CycleAnalysis& analysis) const;
    
    // 根据循环类型添加特定建议
    const std::vector<std::string>& GetTypeSpecificSuggestions(CycleType type) const;
    void AddTypeSpecificSuggestions(CycleAnalysis& analysis) const;
    
    [[nodiscard]] std::string ExtractCommonInterface(const std::vector<std::string>& targets) const;
    [[nodiscard]] std::string CycleTypeToString(CycleType type) const;

    // Cycle classification cache helpers
    [[nodiscard]] std::string ComputeCycleSignature(const std::vector<std::string>& cycle) const;
    [[nodiscard]] CycleAnalysis ClassifyCycleCached(const std::vector<std::string>& cycle) const;

    // Risk score helper
    [[nodiscard]] double ComputeMaintenanceImpact(const CycleAnalysis& cycle) const;
    [[nodiscard]] bool IsOnCriticalBuildPath(const std::string& target) const;

private:
    const std::string workspace_path_;                          // 工作区路径
    const DependencyGraph& graph_;                              // 依赖图引用
    const std::unordered_map<std::string, BazelTarget>& targets_;  // 目标映射引用
    std::shared_ptr<SourceAnalyzer> source_analyzer_;           // 源代码分析器
    // -----------------------------------------------------------------------
    // Thread safety for mutable caches:
    //
    // cache_mutex_ (std::shared_mutex): protects all mutable caches below.
    //   AnalyzeCycles() and AnalyzeUnusedDependencies() populate caches on
    //   first call and return cached results afterward.  Concurrent callers
    //   must synchronize through this mutex to avoid data races.
    //
    //   Shared (reader) lock: checking cache flags, reading cached results.
    //   Exclusive (writer) lock: populating caches for the first time.
    // -----------------------------------------------------------------------
    mutable std::shared_mutex cache_mutex_;

    // 整轮分析级缓存：同一个 SDK 请求里 cycle/unused/多格式输出会复用这里的结果
    mutable bool cycles_cached_{false};
    mutable bool unused_cached_{false};
    mutable std::vector<CycleAnalysis> cached_cycles_;
    mutable std::vector<RemovableDependency> cached_unused_dependencies_;
    // 边级别缓存：避免同一条边反复做代码级/target级判断
    mutable DependencyResultCache code_level_cache_;
    mutable DependencyResultCache target_level_cache_;
    mutable BoolEdgeCache critical_dependency_cache_;
    // Classification cache: cycle signature -> classified CycleAnalysis
    mutable std::unordered_map<std::string, CycleAnalysis> classification_cache_;
    // Critical build path cache
    mutable bool critical_path_computed_{false};
    mutable std::unordered_set<std::string> critical_path_targets_;
}; 
