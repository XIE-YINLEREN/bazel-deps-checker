#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <shared_mutex>
#include <stack>
#include <set>
#include <condition_variable>
#include <future>
#include <chrono>
#include <fstream>

#include "log/logger.h"
#include "struct.h"

// 源文件信息结构
struct SourceInfo {
    std::string path;                               // 源文件路径
    std::string file_name;                          // 文件名
    std::unordered_set<std::string> includes;       // 包含的头文件
};

// 头文件信息结构
struct HeaderInfo {
    std::string path;                               // 头文件路径
    std::string file_name;                          // 文件名
    std::unordered_set<std::string> includes;       // 包含的其他头文件
};

// 目标分析结果结构
struct TargetAnalysis {
    std::unordered_set<std::string> included_headers;   // 所有包含的头文件（递归）
    std::unordered_set<std::string> included_header_names; // 所有包含头文件的文件名
    std::unordered_set<std::string> provided_headers;   // 目标提供的头文件
};

// 可移除的依赖信息
struct RemovableDependency {
    std::string from_target;                // 来源目标
    std::string to_target;                  // 目标依赖
    std::string reason;                     // 移除原因
    ConfidenceLevel confidence{ConfidenceLevel::LOW};  // 置信度
};

// 目标代码度量结构
struct TargetMetrics {
    size_t line_count = 0;                      // 总行数
    size_t include_count = 0;                   // 直接 include 数量
    size_t unique_include_count = 0;            // 去重后的 include 数量
    size_t transitive_include_count = 0;        // 传递依赖的 include 总数
    std::vector<std::string> heavily_included_headers;  // 被频繁包含的头文件
};

// 分析持久化用的文件条目
struct PersistedFileEntry {
    std::string path;
    std::chrono::system_clock::time_point last_modified;
};

class SourceAnalyzer {
public:
    struct RuntimeStats {
        double parse_file_ms{0.0};
        double analyze_target_ms{0.0};
        double dependency_check_ms{0.0};
        double removable_scan_ms{0.0};
        size_t parsed_file_count{0};
        size_t analyzed_target_count{0};
        size_t dependency_check_count{0};
    };

    // 构造函数，接收目标映射
    explicit SourceAnalyzer(const std::unordered_map<std::string, BazelTarget>& targets, const std::string workspace_path);

    // 析构函数
    ~SourceAnalyzer();

    // 分析单个目标（按需分析）
    void AnalyzeTarget(const std::string& target_name);

    // 并行分析多个目标
    void AnalyzeTargetsParallel(const std::vector<std::string>& target_names, size_t max_threads = 0);

    // 检查头文件是否被目标使用
    bool IsHeaderUsed(const std::string& target_name, const std::string& header_path);

    // 检查依赖是否被需要（正确的逻辑：检查目标是否使用了依赖提供的头文件）
    bool IsDependencyNeeded(const std::string& target_name, const std::string& dependency);

    // 获取目标的可移除依赖列表
    std::vector<RemovableDependency> GetRemovableDependencies(const std::string& target_name);

    // 获取目标包含的所有头文件
    const std::unordered_set<std::string>& GetTargetIncludedHeaders(const std::string& target_name);

    // 获取目标提供的所有头文件
    const std::unordered_set<std::string>& GetTargetProvidedHeaders(const std::string& target_name);

    // 获取目标的源文件列表
    std::vector<std::string> GetTargetSourceFiles(const std::string& target_name) const;

    // 获取目标的头文件列表
    std::vector<std::string> GetTargetHeaderFiles(const std::string& target_name) const;

    // 检查目标是否过期（需要重新分析）
    bool IsTargetStale(const std::string& target_name) const;

    // 获取所有需要重新分析的目标
    std::vector<std::string> GetStaleTargets() const;

    // 将分析缓存持久化到文件
    void SaveAnalysisToFile(const std::string& path) const;

    // 从文件加载分析缓存
    bool LoadAnalysisFromFile(const std::string& path);

    // 获取目标的代码度量
    TargetMetrics GetTargetMetrics(const std::string& target_name);

    // 获取 IWYU（Include What You Use）建议
    std::vector<std::string> GetIWYUSuggestions(const std::string& target_name) const;

    // 清空所有缓存
    void ClearCache();

    // 清空指定目标的缓存
    void ClearTargetCache(const std::string& target_name);

    RuntimeStats GetRuntimeStats() const;
    void ResetRuntimeStats();

private:
    // 确保目标已分析
    void EnsureTargetAnalyzed(const std::string& target_name);

    // 解析源文件
    bool ParseSourceFile(const std::string& file_path, SourceInfo& result);

    // 解析头文件
    bool ParseHeaderFile(const std::string& file_path, HeaderInfo& result);
    bool ParseIncludesFromFile(
        const std::string& resolved_path,
        std::unordered_set<std::string>& includes,
        std::string& file_name);

    // 带上下文的 include 解析（支持相对路径解析）
    bool ParseIncludesFromFileWithContext(
        const std::string& resolved_path,
        const std::string& including_file_dir,
        std::unordered_set<std::string>& includes,
        std::string& file_name);

    // 递归分析头文件包含关系
    void RecursivelyAnalyzeHeaderIncludes(const std::string& source_file,
                                         const std::unordered_set<std::string>& direct_includes,
                                         TargetAnalysis& analysis);
    const std::unordered_set<std::string>& GetRecursiveHeaderIncludes(const std::string& header_name);

    // 查找头文件的实际路径
    std::string FindHeaderPath(const std::string& header_name);

    // 解析工作区内文件的实际路径
    std::string ResolveWorkspacePath(const std::string& file_path) const;

    // 从行中提取包含的头文件（同时支持 "" 和 <> 形式）
    void ExtractIncludesFromLine(const std::string& line, std::unordered_set<std::string>& includes) const;

    // 从行中提取包含的头文件（带上下文，支持相对路径解析）
    void ExtractIncludesFromLineWithContext(
        const std::string& line,
        const std::string& including_file_dir,
        std::unordered_set<std::string>& includes);

    // 解析相对路径 include
    std::string ResolveRelativeInclude(const std::string& include_path, const std::string& base_dir) const;

    // 检测是否为系统 include
    bool IsSystemInclude(const std::string& include_path) const;

    // 去除字符串两端的空白字符
    std::string Trim(const std::string& str) const;

    // 获取文件扩展名
    std::string GetFileExtension(const std::string& file_path) const;

    // 判断是否为源文件扩展名
    bool IsSourceFileExtension(const std::string& ext) const;

    // 判断是否为头文件扩展名
    bool IsHeaderFileExtension(const std::string& ext) const;

    // 获取目标所有源文件的最后修改时间
    std::chrono::system_clock::time_point GetTargetLatestModTime(const std::string& target_name) const;

    // 收集单个文件中的行数和 include 数
    bool CollectFileMetrics(const std::string& resolved_path,
                            size_t& out_line_count,
                            std::unordered_set<std::string>& out_includes);

    // 序列化辅助
    void WriteString(std::ostream& os, const std::string& s) const;
    std::string ReadString(std::istream& is) const;
    void WriteStringSet(std::ostream& os, const std::unordered_set<std::string>& set) const;
    void ReadStringSet(std::istream& is, std::unordered_set<std::string>& set);

private:
    const std::string workspace_path_;   // 工作区路径
    const std::unordered_map<std::string, BazelTarget>& targets_;  // 目标映射引用（只读，线程安全）

    // -----------------------------------------------------------------------
    // Thread safety design:
    //
    // analysis_mutex_ (std::mutex, exclusive): protects all mutable state
    //   that is written during analysis.  Every public method that reads or
    //   writes the containers below must hold this mutex.  The lock is never
    //   held while calling other public methods of SourceAnalyzer to prevent
    //   deadlock.  The only exception is EnsureTargetAnalyzed(), which
    //   releases analysis_mutex_ before calling AnalyzeTarget().
    //
    // cache_mutex_ (std::shared_mutex): protects read-heavy caches that are
    //   populated during analysis but frequently queried afterward.  Allows
    //   concurrent reads via shared_lock.  Always acquired AFTER
    //   analysis_mutex_ if both are needed (never the reverse), which
    //   guarantees no deadlock.
    // -----------------------------------------------------------------------

    // --- State protected by analysis_mutex_ ---
    // target -> 聚合后的查询结果；不再长期保存逐文件明细对象
    std::unordered_map<std::string, TargetAnalysis> target_analysis_;
    std::unordered_set<std::string> analyzed_targets_;
    // 反向索引：header basename -> provider targets
    std::unordered_map<std::string, std::unordered_set<std::string>> provided_header_to_targets_;
    // 避免并发重复分析同一个 target
    std::unordered_set<std::string> analyzing_targets_;
    std::condition_variable analysis_cv_;
    mutable std::mutex analysis_mutex_;

    // 分析时间戳缓存：target_name -> 分析完成时的最晚文件修改时间
    std::unordered_map<std::string, std::chrono::system_clock::time_point> analysis_timestamps_;

    // --- State protected by cache_mutex_ (shared_mutex for read-heavy access) ---
    // These caches are written during analysis and read frequently afterward.
    mutable std::shared_mutex cache_mutex_;
    std::unordered_map<std::string, std::string> header_path_cache_;
    // 文件路径解析缓存：原始路径 -> 解析后的可访问路径（可能为空字符串）
    mutable std::unordered_map<std::string, std::string> resolved_path_cache_;
    // 文件级 include 解析缓存
    std::unordered_map<std::string, std::unordered_set<std::string>> parsed_includes_cache_;
    // 打不开的文件只告警一次，避免刷日志
    std::unordered_set<std::string> warned_unreadable_files_;
    // 递归头文件闭包缓存：header path -> recursive includes
    std::unordered_map<std::string, std::unordered_set<std::string>> recursive_header_includes_cache_;
    // target -> dependency 判定缓存
    std::unordered_map<std::string, bool> dependency_needed_cache_;
    // target 级可移除依赖缓存
    std::unordered_map<std::string, std::vector<RemovableDependency>> removable_dependencies_cache_;

    mutable std::mutex stats_mutex_;
    RuntimeStats runtime_stats_;

    // 系统 include 路径前缀集合
    static const std::unordered_set<std::string> kSystemIncludePrefixes;
};
