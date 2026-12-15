#pragma once

#include "cli/CommandLine.h"

#include <functional>
#include <memory>
#include <string>
#include <utility>

// 分析错误码
enum class AnalyzerErrorCode {
    OK = 0,
    INVALID_WORKSPACE,
    BAZEL_NOT_FOUND,
    BAZEL_NOT_EXECUTABLE,
    BAZEL_QUERY_FAILED,
    PARSE_ERROR,
    GRAPH_BUILD_ERROR,
    CYCLE_DETECTION_ERROR,
    ANALYSIS_CANCELLED,
    REPORT_RENDER_ERROR,
    UNKNOWN_ERROR
};

// 分析进度回调
using ProgressCallback = std::function<void(const std::string& stage, double progress, const std::string& message)>;

class BazelAnalyzerSDK {
public:
    struct PerformanceInfo {
        double dependency_prepare_ms{0.0};
        double parser_ms{0.0};
        double graph_build_ms{0.0};
        double cycle_detector_init_ms{0.0};
        double analysis_ms{0.0};
        double cycle_analysis_ms{0.0};
        double unused_analysis_ms{0.0};
        double source_parse_ms{0.0};
        double source_target_analysis_ms{0.0};
        double source_dependency_check_ms{0.0};
        double source_removable_scan_ms{0.0};
        double report_render_ms{0.0};
        double total_ms{0.0};
        bool reused_dependency_context{false};
        size_t source_parsed_file_count{0};
        size_t source_analyzed_target_count{0};
        size_t source_dependency_check_count{0};
    };

    struct DualDependencyReports {
        std::pair<std::string, std::string> cycle;
        std::pair<std::string, std::string> unused;
    };

    explicit BazelAnalyzerSDK(CommandLineArgs args);
    ~BazelAnalyzerSDK();

    static void ClearDependencyContextCache();
    [[nodiscard]] static size_t GetDependencyContextCacheSize();

    void executeCommand();
    [[nodiscard]] std::string renderReport(OutputFormat format);
    [[nodiscard]] std::pair<std::string, std::string> renderJsonAndHtmlReports();
    [[nodiscard]] DualDependencyReports renderDependencyJsonAndHtmlReports();
    [[nodiscard]] PerformanceInfo getLastPerformanceInfo() const;

    // 错误信息获取
    [[nodiscard]] AnalyzerErrorCode getLastErrorCode() const;
    [[nodiscard]] std::string getLastError() const;

    // 进度回调
    void setProgressCallback(ProgressCallback callback);

    // 取消分析
    void cancel();
    [[nodiscard]] bool isCancelled() const;

private:
    class Impl;

    CommandLineArgs args_;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> cancelled_{false};
    ProgressCallback progress_callback_;
    mutable AnalyzerErrorCode last_error_code_{AnalyzerErrorCode::OK};
    mutable std::string last_error_;
};
