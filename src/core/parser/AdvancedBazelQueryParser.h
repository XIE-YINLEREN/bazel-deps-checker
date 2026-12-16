#pragma once

#include <string>
#include <unordered_map>
#include <vector>
#include <iostream>
#include <sstream>
#include <thread>
#include <future>
#include <array>
#include <memory>
#include <filesystem>
#include <algorithm>
#include <mutex>
#include <functional>
#include <chrono>

#include "struct.h"
#include "log/logger.h"

struct ParseStatistics {
    size_t targets_parsed{0};
    size_t parse_errors{0};
    size_t cache_hits{0};
    double parse_time_ms{0.0};
    std::string strategy_used;
};

class AdvancedBazelQueryParser {
public:
    AdvancedBazelQueryParser(const std::string& workspace_path,
                           const std::string& bazel_binary = "bazel",
                           const std::string& target_scope = "//...",
                           bool include_tests = false,
                           const std::vector<std::string>& exclude_patterns = {},
                           int retry_count = 3);

    [[nodiscard]] std::unordered_map<std::string, BazelTarget> ParseWorkspace();
    [[nodiscard]] static bool MatchesTargetPattern(const std::string& label,
                                                   const std::string& pattern);
    static void ClearWorkspaceCache();
    [[nodiscard]] static size_t GetWorkspaceCacheSize();

    [[nodiscard]] ParseStatistics GetParseStatistics() const;
    void ResetParseStatistics();

private:
#ifdef BAZEL_DEPS_CHECKER_PARSER_BENCHMARK
public:
#endif
    // 配置相关
    std::string workspace_path;
    std::string bazel_binary;
    std::string target_scope;
    std::string original_dir;
    std::string query_etr_command;
    bool include_tests_;
    std::vector<std::string> exclude_patterns_;
    int retry_count_;
    
    // 查询策略
    enum class QueryStrategy {
        COMPREHENSIVE,  // 一次性查询
        CONCURRENT      // 并发查询（新的策略）
    };
    
    // 主要查询实现
    [[nodiscard]] std::unordered_map<std::string, BazelTarget> ParseWithComprehensiveQuery();
    [[nodiscard]] std::unordered_map<std::string, BazelTarget> ParseWithConcurrentQueries();
    [[nodiscard]] std::unordered_map<std::string, BazelTarget> ParseWithIndividualQueries();
    
    // 并发查询相关方法
    void QueryTargetDetailsBatch(const std::vector<std::string>& target_labels,
                                std::unordered_map<std::string, BazelTarget>& targets);
    std::vector<BazelTarget> ProcessTargetBatch(const std::vector<std::string>& batch_labels);
    BazelTarget ProcessSingleTarget(const std::string& label);
    
    // 回退策略
    [[nodiscard]] std::unordered_map<std::string, BazelTarget> ParseAllTargetsFallback();
    [[nodiscard]] std::unordered_map<std::string, BazelTarget> ParseAllTargetsConcurrentFallback();
    
    // 目标详情查询
    void QueryTargetDetails(BazelTarget& target);
    
    // 解析输出内容
    [[nodiscard]] std::string ExtractRuleTypeFromLabel(const std::string& label);

    // 命令执行
    [[nodiscard]] std::string ExecuteBazelCommand(const std::string& command);

    // 解析单个目标
    [[nodiscard]] BazelTarget ParseTargetFromLabelKind(const std::string& line);
    void FilterTargets(std::unordered_map<std::string, BazelTarget>& targets) const;

    // 转换Bazel标签为实际文件路径
    [[nodiscard]] std::string ConvertBazelLabelToPath(const std::string& bazel_label);

    // 文本处理
    [[nodiscard]] std::vector<std::string> SplitLines(const std::string& input);

    // 提取规则类型
    [[nodiscard]] std::string ExtractRuleType(const std::string& kind_output);

    // 提取依赖列表
    [[nodiscard]] std::vector<std::string> ExtractDependencies(const std::string& target_label, const std::string& deps_output);
    
    // 目录管理
    void ChangeToWorkspaceDirectory();
    void RestoreOriginalDirectory();
    
    // 环境验证
    [[nodiscard]] bool ValidateBazelEnvironment();

    // 解析统计
    ParseStatistics parse_stats_;
};
