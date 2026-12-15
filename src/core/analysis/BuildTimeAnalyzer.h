#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <chrono>
#include <unordered_map>
#include <mutex>
#include <utility>

namespace bazel_analyzer {

// 前置声明
struct BuildEvent;
struct CriticalPathNode;
struct OptimizationSuggestion;
struct BuildPhaseStats;
struct TargetStats;
struct AnalysisConfig;
struct AnalysisResult;
struct ParseStatistics;
struct CacheComparison;
struct ProfileComparison;
struct TargetBuildBreakdown;
struct BuildTimeTrend;
struct ScoredRecommendation;

class BuildTimeAnalyzer {
public:
    BuildTimeAnalyzer(const std::string& workspace_path = ".",
                      const std::string& bazel_binary = "bazel");

    ~BuildTimeAnalyzer();

    // 静态常量定义
    static const std::string DEFAULT_PROFILE_OPTIONS;
    static const std::string DEFAULT_PROFILE_FILE;

    // 配置设置方法
    void SetWorkspacePath(const std::string& workspace_path);
    void SetBazelBinary(const std::string& bazel_binary);
    void SetBuildTargets(const std::vector<std::string>& targets);

    // 主接口 - 运行完整分析
    [[nodiscard]] AnalysisResult RunFullAnalysis(const std::vector<std::string>& targets = {},
                                  bool force_regenerate = false);

    // 获取分析结果
    [[nodiscard]] std::vector<CriticalPathNode> GetCriticalPath() const;
    [[nodiscard]] std::vector<OptimizationSuggestion> GetOptimizationSuggestions() const;
    [[nodiscard]] BuildPhaseStats GetBuildStats() const;

    // 获取解析统计信息
    [[nodiscard]] ParseStatistics GetParseStatistics() const;

    // 构建配置文件比较
    [[nodiscard]] ProfileComparison CompareProfiles(const std::string& old_profile_path,
                                                     const std::string& new_profile_path) const;

    // 每个目标的构建时间分解
    [[nodiscard]] std::vector<TargetBuildBreakdown> GetTargetBreakdown(size_t top_n = 20) const;

    // 构建时间趋势追踪
    [[nodiscard]] BuildTimeTrend GetBuildTimeTrend(
        const std::string& history_dir = ".bazel-analyzer/history") const;

    // 生成关键路径的可视化JSON（Gantt图 / 火焰图）
    [[nodiscard]] std::string GenerateCriticalPathJson() const;

    // 清理功能
    void ClearAnalysis();

private:
    // 私有实现类
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// 结构体定义放在类外部
enum class EventType {
    ACTION,
    PACKAGE_LOAD,
    ANALYSIS,
    EXECUTION,
    VFS,
    OTHER
};

struct BuildEvent {
    std::string name;
    EventType type;
    std::chrono::microseconds start_time;
    std::chrono::microseconds duration;
    std::string thread_id;
    std::string category;
    std::vector<std::string> dependencies;
    std::string output;
    std::string rule;
    double percentage_of_total;

    BuildEvent(const std::string& n, EventType t,
               std::chrono::microseconds start, std::chrono::microseconds dur)
        : name(n), type(t), start_time(start), duration(dur), percentage_of_total(0.0) {}
};

struct CriticalPathNode {
    std::string event_name;
    std::chrono::microseconds cumulative_duration;
    std::vector<std::string> path;
    std::string rule_type;

    bool operator<(const CriticalPathNode& other) const {
        return cumulative_duration > other.cumulative_duration;
    }
};

struct OptimizationSuggestion {
    enum class Severity {
        HIGH,
        MEDIUM,
        LOW
    };

    std::string issue;
    std::string suggestion;
    Severity severity;
    double estimated_improvement;
    std::vector<std::string> affected_targets;
};

struct BuildPhaseStats {
    std::chrono::microseconds total_duration{0};
    std::chrono::microseconds loading_duration{0};
    std::chrono::microseconds analysis_duration{0};
    std::chrono::microseconds execution_duration{0};
    std::chrono::microseconds vfs_duration{0};
    std::chrono::microseconds other_duration{0};

    std::string longest_loading_event;
    std::chrono::microseconds longest_loading_time{0};
    std::string longest_analysis_event;
    std::chrono::microseconds longest_analysis_time{0};
    std::string longest_execution_event;
    std::chrono::microseconds longest_execution_time{0};

    size_t max_concurrent_actions{0};
    double average_concurrency{0};

    size_t cache_hits{0};
    size_t cache_misses{0};
    double cache_hit_rate{0.0};

    size_t peak_memory_usage{0};
    size_t average_memory_usage{0};

    size_t total_vfs_operations{0};
    size_t vfs_read_operations{0};
    size_t vfs_write_operations{0};
};

struct AnalysisResult {
    bool success{false};
    std::string error_message;
    std::chrono::microseconds generation_time{0};
    std::chrono::microseconds analysis_time{0};
    BuildPhaseStats stats;
    std::vector<OptimizationSuggestion> suggestions;
    std::vector<CriticalPathNode> critical_paths;

    std::string report_path;
    std::string csv_path;
    std::string json_path;
    std::string dot_path;
};

// 解析统计结构体 - 跟踪解析过程中的关键指标
struct ParseStatistics {
    size_t total_events_parsed{0};
    size_t parse_errors{0};
    size_t targets_analyzed{0};
    double elapsed_ms{0.0};
};


struct TargetStats {
    std::string target_name;
    std::chrono::microseconds total_build_time{0};
    std::chrono::microseconds analysis_time{0};
    std::chrono::microseconds execution_time{0};
    std::chrono::microseconds loading_time{0};
    size_t action_count{0};
    size_t vfs_operations{0};
    size_t cache_hits{0};
    size_t cache_misses{0};
    double cache_hit_rate{0.0};

    TargetStats() = default;
    explicit TargetStats(const std::string& name) : target_name(name) {}
};

// ---- New feature structs ----

struct CacheComparison {
    double old_hit_rate{0.0};
    double new_hit_rate{0.0};
    double delta{0.0};
};

struct ProfileComparison {
    std::chrono::microseconds time_delta{0};
    double percentage_change{0.0};
    std::vector<std::string> regressions;    // targets that got slower
    std::vector<std::string> improvements;   // targets that got faster
    CacheComparison cache_comparison;
};

struct TargetBuildBreakdown {
    std::string target;
    std::chrono::microseconds total_time{0};
    std::chrono::microseconds compile_time{0};
    std::chrono::microseconds link_time{0};
    std::chrono::microseconds analysis_time{0};
    size_t action_count{0};
    double percentage_of_total{0.0};
    std::vector<std::string> bottleneck_actions;
};

struct BuildTimeTrend {
    std::vector<std::pair<std::chrono::system_clock::time_point,
                          std::chrono::microseconds>> data_points;
    bool is_improving{false};   // trending faster?
    double slope{0.0};          // microseconds per day
};

struct ScoredRecommendation {
    std::string message;
    double estimated_impact{0.0};   // 0-100 score

    bool operator<(const ScoredRecommendation& other) const {
        return estimated_impact > other.estimated_impact;  // higher impact first
    }
};

} // namespace bazel_analyzer
