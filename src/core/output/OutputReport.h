#pragma once

#include <chrono>
#include <iosfwd>
#include <string>
#include <vector>

#include "analysis/BuildTimeAnalyzer.h"
#include "analysis/CycleDetector.h"
#include "struct.h"

class OutputReport {
public:
    static constexpr const char* kToolVersion = "1.0.0";
    static constexpr const char* kBuildDate = __DATE__;
    static constexpr const char* kBuildTime = __TIME__;

    void SetOutputPath(const std::string& path) { output_path_ = path; }
    void SetIncludeSuggestions(bool include) { include_suggestions_ = include; }
    void SetAnalysisDuration(std::chrono::milliseconds duration) { analysis_duration_ms_ = duration; }

    [[nodiscard]] std::string RenderCycleReport(
        const std::vector<CycleAnalysis>& cycles,
        const OutputFormat& format) const;
    [[nodiscard]] std::string RenderUnusedDependenciesReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        const OutputFormat& format) const;
    [[nodiscard]] std::string RenderBuildTimeReport(
        const bazel_analyzer::AnalysisResult& result,
        const OutputFormat& format) const;

    // DOT (Graphviz) 格式导出
    [[nodiscard]] std::string RenderCycleDotReport(
        const std::vector<CycleAnalysis>& cycles) const;
    [[nodiscard]] std::string RenderUnusedDepsDotReport(
        const std::vector<RemovableDependency>& unused_dependencies) const;

    // CSV 格式导出
    [[nodiscard]] std::string RenderUnusedDepsCsvReport(
        const std::vector<RemovableDependency>& unused_dependencies) const;

    // SARIF v2.1.0 格式导出
    [[nodiscard]] std::string RenderSarifReport(
        const std::vector<CycleAnalysis>& cycles,
        const std::vector<RemovableDependency>& unused) const;

    // Diff 报告：对比两次分析结果的变化
    [[nodiscard]] std::string RenderDiffReport(
        const std::vector<CycleAnalysis>& old_cycles,
        const std::vector<CycleAnalysis>& new_cycles,
        const OutputFormat& format) const;

    void GenerateCycleReport(const std::vector<CycleAnalysis>& cycles, const OutputFormat& format) const;
    void GenerateUnusedDependenciesReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        const OutputFormat& format) const;
    void GenerateBuildTimeReport(
        const bazel_analyzer::AnalysisResult& result,
        const OutputFormat& format) const;

private:
    void GenerateCycleReport(
        const std::vector<CycleAnalysis>& cycles,
        const OutputFormat& format,
        std::ostream& output_stream) const;
    void GenerateUnusedDependenciesReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        const OutputFormat& format,
        std::ostream& output_stream) const;
    void GenerateBuildTimeReport(
        const bazel_analyzer::AnalysisResult& result,
        const OutputFormat& format,
        std::ostream& output_stream) const;

    void GenerateCycleConsoleReport(const std::vector<CycleAnalysis>& cycles, std::ostream& os) const;
    void GenerateCycleMarkdownReport(const std::vector<CycleAnalysis>& cycles, std::ostream& os) const;
    void GenerateCycleJsonReport(const std::vector<CycleAnalysis>& cycles, std::ostream& os) const;
    void GenerateCycleHtmlReport(const std::vector<CycleAnalysis>& cycles, std::ostream& os) const;

    void GenerateUnusedDependenciesConsoleReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        std::ostream& os) const;
    void GenerateUnusedDependenciesMarkdownReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        std::ostream& os) const;
    void GenerateUnusedDependenciesJsonReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        std::ostream& os) const;
    void GenerateUnusedDependenciesHtmlReport(
        const std::vector<RemovableDependency>& unused_dependencies,
        std::ostream& os) const;

    void GenerateBuildTimeConsoleReport(
        const bazel_analyzer::AnalysisResult& result,
        std::ostream& os) const;
    void GenerateBuildTimeMarkdownReport(
        const bazel_analyzer::AnalysisResult& result,
        std::ostream& os) const;
    void GenerateBuildTimeJsonReport(
        const bazel_analyzer::AnalysisResult& result,
        std::ostream& os) const;
    void GenerateBuildTimeHtmlReport(
        const bazel_analyzer::AnalysisResult& result,
        std::ostream& os) const;

    // SARIF 内部生成方法
    void GenerateSarifReport(
        const std::vector<CycleAnalysis>& cycles,
        const std::vector<RemovableDependency>& unused,
        std::ostream& os) const;

    [[nodiscard]] std::string FormatCyclePath(const std::vector<std::string>& cycle) const;
    [[nodiscard]] std::string FormatDuration(std::chrono::microseconds duration) const;
    [[nodiscard]] std::string ConfidenceLevelToString(ConfidenceLevel level) const;
    [[nodiscard]] std::string SeverityToString(bazel_analyzer::OptimizationSuggestion::Severity severity) const;
    [[nodiscard]] std::string EscapeJsonString(const std::string& str) const;
    [[nodiscard]] std::string EscapeHtmlString(const std::string& str) const;
    [[nodiscard]] std::string EscapeCsvField(const std::string& str) const;
    [[nodiscard]] std::string EscapeDotId(const std::string& str) const;
    [[nodiscard]] std::string GetCurrentTimestamp() const;
    [[nodiscard]] std::string GetCurrentTimestampISO8601() const;

    // SARIF helper: compute a stable fingerprint for deduplication
    [[nodiscard]] std::string ComputeSarifFingerprint(
        const std::string& rule_id,
        const std::string& message,
        const std::string& location_uri) const;

    void WriteJsonStringArray(
        std::ostream& os,
        const std::vector<std::string>& values,
        bool multiline,
        const std::string& indent = std::string()) const;
    void WriteJsonMetadata(std::ostream& os, const std::string& indent) const;

    void WriteHtmlDocumentStart(std::ostream& os, const std::string& title) const;
    void WriteHtmlDocumentEnd(std::ostream& os) const;
    void WriteHtmlHeader(
        std::ostream& os,
        const std::string& title,
        const std::vector<std::pair<std::string, std::string>>& meta_items) const;
    void WriteHtmlMetricCard(
        std::ostream& os,
        const std::string& label,
        const std::string& value,
        const std::string& tone = "default") const;
    void WriteHtmlTableOfContents(
        std::ostream& os,
        const std::vector<std::pair<std::string, std::string>>& entries) const;
    void WriteHtmlSeverityDashboard(
        std::ostream& os,
        int critical_count,
        int high_count,
        int medium_count,
        int low_count,
        int info_count) const;

    // ANSI 颜色辅助
    [[nodiscard]] static bool IsTerminalOutput(const std::ostream& os);
    [[nodiscard]] static std::string AnsiColor(const std::string& code);
    [[nodiscard]] static std::string AnsiReset();
    [[nodiscard]] static std::string AnsiBold(const std::string& text);
    [[nodiscard]] static std::string AnsiGreen(const std::string& text);
    [[nodiscard]] static std::string AnsiYellow(const std::string& text);
    [[nodiscard]] static std::string AnsiRed(const std::string& text);

    std::string output_path_;
    bool include_suggestions_{true};
    std::chrono::milliseconds analysis_duration_ms_{0};
};
