#pragma once

#include <string>
#include <vector>


struct BazelTarget {
    std::string name;
    std::string path;
    std::string full_label;
    std::string rule_type;
    std::vector<std::string> deps;
    std::vector<std::string> srcs;
    std::vector<std::string> hdrs;
    bool empty() const { return name.empty(); }
};

enum class ExecuteFunction {
    UNUSED_DEPENDENCY_CHECK,        // 未使用依赖检查
    CYCLIC_DEPENDENCY_DETECTION,    // 循环依赖检测
    BUILD_TIME_ANALYZE,             // 构建时间分析
};


enum class OutputFormat {
    CONSOLE,    // 控制台输出
    MARKDOWN,   // Markdown格式
    JSON,       // JSON格式
    HTML,       // HTML格式
    DOT,        // DOT (Graphviz) 格式
    CSV,        // CSV 格式
    SARIF       // SARIF (Static Analysis Results Interchange Format) v2.1.0
};


enum class ConfidenceLevel {
    HIGH,   // 明确的未使用依赖
    MEDIUM, // 可能未使用的依赖
    LOW     // 需要进一步验证的依赖
};