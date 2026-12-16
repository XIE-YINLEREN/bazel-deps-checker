#include "OutputReport.h"

#include <algorithm>
#include <ctime>
#include <array>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

template <typename Writer>
void WriteToConfiguredOutput(const std::string& output_path, Writer&& writer) {
    if (output_path.empty()) {
        writer(std::cout);
        return;
    }

    std::ofstream file(output_path);
    if (file.is_open()) {
        writer(file);
        return;
    }

    std::cerr << "Error: Cannot open output file: " << output_path << std::endl;
    writer(std::cout);
}

using GroupedDependencies = std::map<std::string, std::vector<const RemovableDependency*>>;

GroupedDependencies GroupDependencies(const std::vector<RemovableDependency>& unused_dependencies) {
    GroupedDependencies grouped;
    for (const auto& dep : unused_dependencies) {
        grouped[dep.from_target].push_back(&dep);
    }
    return grouped;
}

struct ConfidenceSummary {
    int high{0};
    int medium{0};
    int low{0};
};

struct UnusedDependenciesView {
    GroupedDependencies grouped_dependencies;
    ConfidenceSummary confidence_summary;
};

struct CycleItemView {
    std::string type;
    std::string path;
    bool show_suggestions{false};
};

struct CycleReportView {
    size_t total_removable_dependencies{0};
    std::vector<CycleItemView> items;
};

struct BuildTimePhaseRow {
    const char* label;
    std::chrono::microseconds duration;
};

bool ShouldIncludeSuggestions(bool include_suggestions, const std::vector<std::string>& suggestions) {
    return include_suggestions && !suggestions.empty();
}

bool IsSupportedBuildTimeFormat(OutputFormat format) {
    switch (format) {
        case OutputFormat::CONSOLE:
        case OutputFormat::MARKDOWN:
        case OutputFormat::JSON:
        case OutputFormat::HTML:
            return true;
        case OutputFormat::DOT:
        case OutputFormat::CSV:
        case OutputFormat::SARIF:
            return false;
    }
    return false;
}

void ValidateBuildTimeFormat(OutputFormat format) {
    if (!IsSupportedBuildTimeFormat(format)) {
        throw std::invalid_argument(
            "Build-time reports support console, markdown, json, and html formats only");
    }
}

bool IsSupportedCycleFormat(OutputFormat format) {
    switch (format) {
        case OutputFormat::CONSOLE:
        case OutputFormat::MARKDOWN:
        case OutputFormat::JSON:
        case OutputFormat::HTML:
        case OutputFormat::DOT:
        case OutputFormat::SARIF:
            return true;
        case OutputFormat::CSV:
            return false;
    }
    return false;
}

void ValidateCycleFormat(OutputFormat format) {
    if (!IsSupportedCycleFormat(format)) {
        throw std::invalid_argument(
            "Output format 'csv' is not supported for cycle analysis.");
    }
}

std::string CycleTypeToString(CycleType type);
std::string BuildCyclePath(const std::vector<std::string>& cycle) {
    size_t total = 0;
    for (const auto& s : cycle) total += s.size();
    total += (cycle.size() > 0 ? (cycle.size() - 1) * 4 : 0);  // " → " is ~3 bytes per separator, estimate
    std::string result;
    result.reserve(total);
    for (size_t index = 0; index < cycle.size(); ++index) {
        result += cycle[index];
        if (index + 1 < cycle.size()) {
            result += " \xe2\x86\x92 ";  // UTF-8 for →
        }
    }
    return result;
}

std::string JoinPath(const std::vector<std::string>& path, std::string_view separator) {
    size_t total = 0;
    for (const auto& s : path) total += s.size();
    total += (path.size() > 0 ? (path.size() - 1) * separator.size() : 0);
    std::string result;
    result.reserve(total);
    for (size_t index = 0; index < path.size(); ++index) {
        result += path[index];
        if (index + 1 < path.size()) {
            result += separator;
        }
    }
    return result;
}

std::string ConfidenceTone(ConfidenceLevel confidence) {
    switch (confidence) {
        case ConfidenceLevel::HIGH:
            return "success";
        case ConfidenceLevel::MEDIUM:
            return "warning";
        case ConfidenceLevel::LOW:
            return "danger";
    }
}

std::string SeverityTone(bazel_analyzer::OptimizationSuggestion::Severity severity) {
    switch (severity) {
        case bazel_analyzer::OptimizationSuggestion::Severity::HIGH:
            return "danger";
        case bazel_analyzer::OptimizationSuggestion::Severity::MEDIUM:
            return "warning";
        case bazel_analyzer::OptimizationSuggestion::Severity::LOW:
            return "default";
    }
}

std::string JoinTargetsPlain(const std::vector<std::string>& targets) {
    return JoinPath(targets, ", ");
}

std::string JoinTargetsMarkdown(const std::vector<std::string>& targets) {
    size_t total = 0;
    for (const auto& s : targets) total += s.size() + 2;  // backticks
    total += (targets.size() > 0 ? (targets.size() - 1) * 2 : 0);  // ", "
    std::string result;
    result.reserve(total);
    for (size_t index = 0; index < targets.size(); ++index) {
        result += '`';
        result += targets[index];
        result += '`';
        if (index + 1 < targets.size()) {
            result += ", ";
        }
    }
    return result;
}

ConfidenceSummary SummarizeConfidence(const std::vector<RemovableDependency>& unused_dependencies) {
    ConfidenceSummary summary;
    for (const auto& dep : unused_dependencies) {
        switch (dep.confidence) {
            case ConfidenceLevel::HIGH:
                ++summary.high;
                break;
            case ConfidenceLevel::MEDIUM:
                ++summary.medium;
                break;
            case ConfidenceLevel::LOW:
                ++summary.low;
                break;
        }
    }
    return summary;
}

UnusedDependenciesView PrepareUnusedDependenciesView(
    const std::vector<RemovableDependency>& unused_dependencies) {
    return {
        GroupDependencies(unused_dependencies),
        SummarizeConfidence(unused_dependencies),
    };
}

CycleReportView PrepareCycleReportView(
    const std::vector<CycleAnalysis>& cycles,
    bool include_suggestions) {
    CycleReportView view;
    view.items.reserve(cycles.size());

    for (const auto& cycle : cycles) {
        view.total_removable_dependencies += cycle.removable_dependencies.size();
        view.items.emplace_back(CycleItemView{
            CycleTypeToString(cycle.cycle_type),
            BuildCyclePath(cycle.cycle),
            include_suggestions && !cycle.suggested_fixes.empty(),
        });
    }

    return view;
}

double ToSeconds(std::chrono::microseconds duration) {
    return static_cast<double>(duration.count()) / 1000000.0;
}

std::string CycleTypeToString(CycleType type) {
    std::ostringstream os;
    os << type;
    return os.str();
}

std::vector<std::pair<std::string, std::string>> CollectArtifacts(
    const bazel_analyzer::AnalysisResult& result) {
    std::vector<std::pair<std::string, std::string>> artifacts;
    if (!result.report_path.empty()) {
        artifacts.emplace_back("report", result.report_path);
    }
    if (!result.csv_path.empty()) {
        artifacts.emplace_back("csv", result.csv_path);
    }
    if (!result.json_path.empty()) {
        artifacts.emplace_back("json", result.json_path);
    }
    if (!result.dot_path.empty()) {
        artifacts.emplace_back("dot", result.dot_path);
    }
    return artifacts;
}

std::array<BuildTimePhaseRow, 5> CollectBuildTimePhaseRows(
    const bazel_analyzer::AnalysisResult& result) {
    return {{
        {"loading", result.stats.loading_duration},
        {"analysis", result.stats.analysis_duration},
        {"execution", result.stats.execution_duration},
        {"vfs", result.stats.vfs_duration},
        {"other", result.stats.other_duration},
    }};
}

template <typename EscapeFn>
void WriteJsonStringMap(
    std::ostream& os,
    const std::vector<std::pair<std::string, std::string>>& entries,
    EscapeFn&& escape) {
    os << "{";
    for (size_t index = 0; index < entries.size(); ++index) {
        const auto& [name, value] = entries[index];
        if (index > 0) {
            os << ", ";
        }
        os << "\"" << escape(name) << "\": "
           << "\"" << escape(value) << "\"";
    }
    os << "}";
}

template <typename Item, typename Writer>
void WriteJsonObjectArray(
    std::ostream& os,
    const std::vector<Item>& items,
    Writer&& writer) {
    os << "[\n";
    for (size_t index = 0; index < items.size(); ++index) {
        writer(items[index]);
        if (index + 1 < items.size()) {
            os << ",";
        }
        os << "\n";
    }
    os << "    ]";
}

void WriteBuildTimePhaseStatsJson(
    std::ostream& os,
    const std::array<BuildTimePhaseRow, 5>& phase_rows) {
    os << "    \"phase_stats\": {\n";
    for (size_t index = 0; index < phase_rows.size(); ++index) {
        const auto& row = phase_rows[index];
        os << "      \"" << row.label << "_seconds\": " << ToSeconds(row.duration);
        if (index + 1 < phase_rows.size()) {
            os << ",";
        }
        os << "\n";
    }
    os << "    },\n";
}

template <typename Writer>
void WriteBuildTimeSuggestions(
    const bazel_analyzer::AnalysisResult& result,
    Writer&& writer) {
    for (const auto& suggestion : result.suggestions) {
        writer(suggestion);
    }
}

template <typename Writer>
void WriteArtifacts(
    const std::vector<std::pair<std::string, std::string>>& artifacts,
    Writer&& writer) {
    for (const auto& artifact : artifacts) {
        writer(artifact);
    }
}

template <typename Payload, typename ConsoleFn, typename MarkdownFn, typename JsonFn, typename HtmlFn>
void DispatchReportByFormat(
    const OutputReport& report,
    const Payload& payload,
    const OutputFormat& format,
    std::ostream& output_stream,
    ConsoleFn console_fn,
    MarkdownFn markdown_fn,
    JsonFn json_fn,
    HtmlFn html_fn) {
    switch (format) {
        case OutputFormat::CONSOLE:
            (report.*console_fn)(payload, output_stream);
            break;
        case OutputFormat::MARKDOWN:
            (report.*markdown_fn)(payload, output_stream);
            break;
        case OutputFormat::JSON:
            (report.*json_fn)(payload, output_stream);
            break;
        case OutputFormat::HTML:
            (report.*html_fn)(payload, output_stream);
            break;
        case OutputFormat::DOT:
        case OutputFormat::CSV:
        case OutputFormat::SARIF:
            // DOT/CSV/SARIF are handled via Render* overloads; fallback to console here.
            (report.*console_fn)(payload, output_stream);
            break;
    }
}

}  // namespace

std::string OutputReport::RenderCycleReport(
    const std::vector<CycleAnalysis>& cycles,
    const OutputFormat& format) const {
    ValidateCycleFormat(format);
    if (format == OutputFormat::DOT) {
        return RenderCycleDotReport(cycles);
    }
    if (format == OutputFormat::SARIF) {
        return RenderSarifReport(cycles, {});
    }
    std::ostringstream os;
    GenerateCycleReport(cycles, format, os);
    return os.str();
}

std::string OutputReport::RenderUnusedDependenciesReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    const OutputFormat& format) const {
    if (format == OutputFormat::DOT) {
        return RenderUnusedDepsDotReport(unused_dependencies);
    }
    if (format == OutputFormat::CSV) {
        return RenderUnusedDepsCsvReport(unused_dependencies);
    }
    if (format == OutputFormat::SARIF) {
        return RenderSarifReport({}, unused_dependencies);
    }
    std::ostringstream os;
    GenerateUnusedDependenciesReport(unused_dependencies, format, os);
    return os.str();
}

std::string OutputReport::RenderBuildTimeReport(
    const bazel_analyzer::AnalysisResult& result,
    const OutputFormat& format) const {
    ValidateBuildTimeFormat(format);
    std::ostringstream os;
    GenerateBuildTimeReport(result, format, os);
    return os.str();
}

void OutputReport::GenerateCycleReport(
    const std::vector<CycleAnalysis>& cycles,
    const OutputFormat& format) const {
    ValidateCycleFormat(format);
    WriteToConfiguredOutput(output_path_, [this, &cycles, &format](std::ostream& os) {
        GenerateCycleReport(cycles, format, os);
    });
}

void OutputReport::GenerateUnusedDependenciesReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    const OutputFormat& format) const {
    WriteToConfiguredOutput(output_path_, [this, &unused_dependencies, &format](std::ostream& os) {
        GenerateUnusedDependenciesReport(unused_dependencies, format, os);
    });
}

void OutputReport::GenerateBuildTimeReport(
    const bazel_analyzer::AnalysisResult& result,
    const OutputFormat& format) const {
    ValidateBuildTimeFormat(format);
    WriteToConfiguredOutput(output_path_, [this, &result, &format](std::ostream& os) {
        GenerateBuildTimeReport(result, format, os);
    });
}

void OutputReport::GenerateCycleReport(
    const std::vector<CycleAnalysis>& cycles,
    const OutputFormat& format,
    std::ostream& output_stream) const {
    ValidateCycleFormat(format);
    if (format == OutputFormat::DOT) {
        output_stream << RenderCycleDotReport(cycles);
        return;
    }
    if (format == OutputFormat::SARIF) {
        output_stream << RenderSarifReport(cycles, {});
        return;
    }
    DispatchReportByFormat(
        *this,
        cycles,
        format,
        output_stream,
        &OutputReport::GenerateCycleConsoleReport,
        &OutputReport::GenerateCycleMarkdownReport,
        &OutputReport::GenerateCycleJsonReport,
        &OutputReport::GenerateCycleHtmlReport);
}

void OutputReport::GenerateUnusedDependenciesReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    const OutputFormat& format,
    std::ostream& output_stream) const {
    if (format == OutputFormat::DOT) {
        output_stream << RenderUnusedDepsDotReport(unused_dependencies);
        return;
    }
    if (format == OutputFormat::CSV) {
        output_stream << RenderUnusedDepsCsvReport(unused_dependencies);
        return;
    }
    if (format == OutputFormat::SARIF) {
        output_stream << RenderSarifReport({}, unused_dependencies);
        return;
    }
    DispatchReportByFormat(
        *this,
        unused_dependencies,
        format,
        output_stream,
        &OutputReport::GenerateUnusedDependenciesConsoleReport,
        &OutputReport::GenerateUnusedDependenciesMarkdownReport,
        &OutputReport::GenerateUnusedDependenciesJsonReport,
        &OutputReport::GenerateUnusedDependenciesHtmlReport);
}

void OutputReport::GenerateBuildTimeReport(
    const bazel_analyzer::AnalysisResult& result,
    const OutputFormat& format,
    std::ostream& output_stream) const {
    ValidateBuildTimeFormat(format);
    DispatchReportByFormat(
        *this,
        result,
        format,
        output_stream,
        &OutputReport::GenerateBuildTimeConsoleReport,
        &OutputReport::GenerateBuildTimeMarkdownReport,
        &OutputReport::GenerateBuildTimeJsonReport,
        &OutputReport::GenerateBuildTimeHtmlReport);
}

void OutputReport::GenerateUnusedDependenciesConsoleReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    std::ostream& os) const {
    const bool use_color = IsTerminalOutput(os);

    if (unused_dependencies.empty()) {
        if (use_color) {
            os << AnsiGreen("✓ 未发现可移除的依赖") << "\n";
        } else {
            os << "✓ 未发现可移除的依赖\n";
        }
        return;
    }

    const auto view = PrepareUnusedDependenciesView(unused_dependencies);

    os << "========================================\n";
    if (use_color) {
        os << "   " << AnsiBold("未使用依赖分析报告") << "\n";
    } else {
        os << "   未使用依赖分析报告\n";
    }
    os << "   生成时间: ";
    if (use_color) {
        os << AnsiColor("36") << GetCurrentTimestamp() << AnsiReset() << "\n";
    } else {
        os << GetCurrentTimestamp() << "\n";
    }
    os << "   发现未使用依赖数量: ";
    if (use_color) {
        os << AnsiYellow(std::to_string(unused_dependencies.size())) << "\n";
    } else {
        os << unused_dependencies.size() << "\n";
    }
    os << "========================================\n\n";

    for (const auto& [from_target, deps] : view.grouped_dependencies) {
        if (use_color) {
            os << "目标: " << AnsiBold(from_target) << "\n";
        } else {
            os << "目标: " << from_target << "\n";
        }
        os << "├─ 可移除依赖数量: " << deps.size() << "\n";
        os << "├─ 可移除依赖列表:\n";

        for (size_t index = 0; index < deps.size(); ++index) {
            const auto& dep = *deps[index];
            os << "   " << (index + 1) << ". " << dep.to_target;
            if (!dep.reason.empty()) {
                os << " (" << dep.reason << ")";
            }
            if (use_color) {
                std::string confidence_str = ConfidenceLevelToString(dep.confidence);
                if (dep.confidence == ConfidenceLevel::HIGH) {
                    os << " [置信度: " << AnsiGreen(confidence_str) << "]";
                } else if (dep.confidence == ConfidenceLevel::MEDIUM) {
                    os << " [置信度: " << AnsiYellow(confidence_str) << "]";
                } else {
                    os << " [置信度: " << AnsiRed(confidence_str) << "]";
                }
            } else {
                os << " [置信度: " << ConfidenceLevelToString(dep.confidence) << "]";
            }
            os << "\n";
        }
        os << "\n";
    }

    os << "========================================\n";
    if (use_color) {
        os << AnsiBold("统计信息:") << "\n";
    } else {
        os << "统计信息:\n";
    }
    if (use_color) {
        os << "- 高置信度依赖: " << AnsiGreen(std::to_string(view.confidence_summary.high) + " 个") << "\n";
        os << "- 中置信度依赖: " << AnsiYellow(std::to_string(view.confidence_summary.medium) + " 个") << "\n";
        os << "- 低置信度依赖: " << AnsiRed(std::to_string(view.confidence_summary.low) + " 个") << "\n\n";
    } else {
        os << "- 高置信度依赖: " << view.confidence_summary.high << " 个\n";
        os << "- 中置信度依赖: " << view.confidence_summary.medium << " 个\n";
        os << "- 低置信度依赖: " << view.confidence_summary.low << " 个\n\n";
    }
    os << "操作建议:\n";
    if (use_color) {
        os << AnsiGreen("1. 高置信度依赖可以安全移除") << "\n";
        os << AnsiYellow("2. 中置信度依赖建议进一步验证") << "\n";
        os << AnsiRed("3. 低置信度依赖需要谨慎处理") << "\n";
    } else {
        os << "1. 高置信度依赖可以安全移除\n";
        os << "2. 中置信度依赖建议进一步验证\n";
        os << "3. 低置信度依赖需要谨慎处理\n";
    }
    os << "========================================\n";
}

void OutputReport::GenerateUnusedDependenciesMarkdownReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    std::ostream& os) const {
    os << "# 未使用依赖分析报告\n\n";
    os << "- **生成时间**: " << GetCurrentTimestamp() << "\n";
    os << "- **发现未使用依赖数量**: " << unused_dependencies.size() << "\n\n";

    if (unused_dependencies.empty()) {
        os << "✓ 未发现可移除的依赖\n";
        return;
    }

    const auto view = PrepareUnusedDependenciesView(unused_dependencies);

    os << "## 依赖详情\n\n";
    for (const auto& [from_target, deps] : view.grouped_dependencies) {
        os << "### " << from_target << "\n\n";
        os << "**可移除依赖数量**: " << deps.size() << "\n\n";
        os << "| 依赖目标                | 移除原因               | 置信度     |\n";
        os << "|-------------------------|------------------------|------------|\n";

        for (const auto* dep : deps) {
            os << "| " << dep->to_target << " | " << dep->reason << " | "
               << ConfidenceLevelToString(dep->confidence) << " |\n";
        }
        os << "\n";
    }

    os << "## 统计信息\n\n";
    os << "| 置信度     | 数量 |\n";
    os << "|------------|------|\n";
    os << "| **高置信度** | " << view.confidence_summary.high << " |\n";
    os << "| **中置信度** | " << view.confidence_summary.medium << " |\n";
    os << "| **低置信度** | " << view.confidence_summary.low << " |\n\n";
    os << "## 操作建议\n\n";
    os << "| 优先级 | 置信度     | 建议                                         |\n";
    os << "|--------|------------|-----------------------------------------------|\n";
    os << "| 1      | **高置信度** | 可以安全移除，移除后应进行编译测试             |\n";
    os << "| 2      | **中置信度** | 建议进一步验证，检查是否存在间接依赖关系       |\n";
    os << "| 3      | **低置信度** | 需要谨慎处理，可能需要深入分析源代码           |\n";
}

void OutputReport::GenerateUnusedDependenciesJsonReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    std::ostream& os) const {
    const auto view = PrepareUnusedDependenciesView(unused_dependencies);

    os << "{\n";
    os << "  \"unused_dependencies_report\": {\n";
    WriteJsonMetadata(os, "    ");
    os << "    \"timestamp\": \"" << EscapeJsonString(GetCurrentTimestamp()) << "\",\n";
    os << "    \"total_unused_dependencies\": " << unused_dependencies.size() << ",\n";
    os << "    \"statistics\": {\n";
    os << "      \"high_confidence\": " << view.confidence_summary.high << ",\n";
    os << "      \"medium_confidence\": " << view.confidence_summary.medium << ",\n";
    os << "      \"low_confidence\": " << view.confidence_summary.low << "\n";
    os << "    },\n";
    os << "    \"grouped_dependencies\": [\n";

    bool first_group = true;
    for (const auto& [from_target, deps] : view.grouped_dependencies) {
        if (!first_group) {
            os << ",\n";
        }
        first_group = false;

        os << "      {\n";
        os << "        \"from_target\": \"" << EscapeJsonString(from_target) << "\",\n";
        os << "        \"count\": " << deps.size() << ",\n";
        os << "        \"dependencies\": [\n";

        for (size_t index = 0; index < deps.size(); ++index) {
            const auto& dep = *deps[index];
            if (index > 0) {
                os << ",\n";
            }
            os << "          {\n";
            os << "            \"to_target\": \"" << EscapeJsonString(dep.to_target) << "\",\n";
            os << "            \"reason\": \"" << EscapeJsonString(dep.reason) << "\",\n";
            os << "            \"confidence\": \"" << ConfidenceLevelToString(dep.confidence) << "\"\n";
            os << "          }";
        }

        os << "\n        ]\n";
        os << "      }";
    }

    os << "\n    ]\n";
    os << "  }\n";
    os << "}\n";
}

void OutputReport::GenerateUnusedDependenciesHtmlReport(
    const std::vector<RemovableDependency>& unused_dependencies,
    std::ostream& os) const {
    const auto view = PrepareUnusedDependenciesView(unused_dependencies);

    WriteHtmlDocumentStart(os, "未使用依赖分析报告");
    WriteHtmlHeader(os,
                    "未使用依赖分析报告",
                    {{"生成时间", GetCurrentTimestamp()},
                     {"发现未使用依赖数量", std::to_string(unused_dependencies.size())}});

    // Table of contents
    WriteHtmlTableOfContents(os,
        {{"stats-overview", "统计概览"},
         {"deps-detail", "依赖详情"}});

    // Severity dashboard using confidence levels as severity proxy
    WriteHtmlSeverityDashboard(os, 0, view.confidence_summary.high, view.confidence_summary.medium, view.confidence_summary.low, 0);

    os << "  <section id=\"stats-overview\" class=\"panel\">\n";
    os << "    <div class=\"panel-header\">\n";
    os << "      <h2>统计概览</h2>\n";
    os << "      <p>快速查看不同置信度下的可移除依赖数量。</p>\n";
    os << "    </div>\n";
    os << "    <div class=\"metric-grid\">\n";
    WriteHtmlMetricCard(os, "高置信度", std::to_string(view.confidence_summary.high), "success");
    WriteHtmlMetricCard(os, "中置信度", std::to_string(view.confidence_summary.medium), "warning");
    WriteHtmlMetricCard(os, "低置信度", std::to_string(view.confidence_summary.low), "danger");
    WriteHtmlMetricCard(os, "目标分组数", std::to_string(view.grouped_dependencies.size()));
    os << "    </div>\n";
    os << "  </section>\n";

    if (unused_dependencies.empty()) {
        os << "  <section class=\"panel empty-state\">\n";
        os << "    <h2>没有发现可移除依赖</h2>\n";
        os << "    <p>当前工作区中没有命中未使用依赖规则。</p>\n";
        os << "  </section>\n";
        WriteHtmlDocumentEnd(os);
        return;
    }

    os << "  <section id=\"deps-detail\" class=\"panel\">\n";
    os << "    <div class=\"panel-header panel-header-inline\">\n";
    os << "      <div>\n";
    os << "        <h2>依赖详情</h2>\n";
    os << "        <p>支持按目标名或依赖名搜索，点击分组可展开详细条目。</p>\n";
    os << "      </div>\n";
    os << "      <label class=\"search-box\">\n";
    os << "        <span>搜索</span>\n";
    os << "        <input id=\"unused-search\" type=\"search\" placeholder=\"输入 target 或 dependency\" oninput=\"filterUnusedGroups()\">\n";
    os << "      </label>\n";
    os << "    </div>\n";

    for (const auto& [from_target, deps] : view.grouped_dependencies) {
        os << "    <details class=\"group-card unused-group\" data-search=\""
           << EscapeHtmlString(from_target);
        for (const auto* dep : deps) {
            os << " " << EscapeHtmlString(dep->to_target) << " " << EscapeHtmlString(dep->reason);
        }
        os << "\" open>\n";
        os << "      <summary>\n";
        os << "        <div>\n";
        os << "          <strong>" << EscapeHtmlString(from_target) << "</strong>\n";
        os << "          <span class=\"muted\">" << deps.size() << " 个可移除依赖</span>\n";
        os << "        </div>\n";
        os << "        <span class=\"chip\">Target</span>\n";
        os << "      </summary>\n";
        os << "      <div class=\"stack-list\">\n";

        for (const auto* dep : deps) {
            const std::string tone = ConfidenceTone(dep->confidence);

            os << "        <article class=\"item-card tone-" << tone << "\">\n";
            os << "          <div class=\"item-main\">\n";
            os << "            <h3>" << EscapeHtmlString(dep->to_target) << "</h3>\n";
            os << "            <p>" << EscapeHtmlString(dep->reason) << "</p>\n";
            os << "          </div>\n";
            os << "          <div class=\"item-side\">\n";
            os << "            <span class=\"chip chip-" << tone << "\">"
               << EscapeHtmlString(ConfidenceLevelToString(dep->confidence)) << "</span>\n";
            os << "          </div>\n";
            os << "        </article>\n";
        }

        os << "      </div>\n";
        os << "    </details>\n";
    }
    os << "  </section>\n";

    os << "  <script>\n";
    os << "    function filterUnusedGroups() {\n";
    os << "      const query = document.getElementById('unused-search').value.toLowerCase();\n";
    os << "      document.querySelectorAll('.unused-group').forEach((group) => {\n";
    os << "        const haystack = (group.dataset.search || '').toLowerCase();\n";
    os << "        group.style.display = !query || haystack.includes(query) ? '' : 'none';\n";
    os << "      });\n";
    os << "    }\n";
    os << "  </script>\n";
    WriteHtmlDocumentEnd(os);
}

void OutputReport::GenerateCycleConsoleReport(
    const std::vector<CycleAnalysis>& cycles,
    std::ostream& os) const {
    const bool use_color = IsTerminalOutput(os);

    if (cycles.empty()) {
        if (use_color) {
            os << AnsiGreen("未发现循环依赖") << "\n";
        } else {
            os << "未发现循环依赖\n";
        }
        return;
    }

    os << "========================================\n";
    if (use_color) {
        os << "   " << AnsiBold("循环依赖分析报告") << "\n";
    } else {
        os << "   循环依赖分析报告\n";
    }
    os << "   生成时间: ";
    if (use_color) {
        os << AnsiColor("36") << GetCurrentTimestamp() << AnsiReset() << "\n";
    } else {
        os << GetCurrentTimestamp() << "\n";
    }
    os << "   发现循环数量: ";
    if (use_color) {
        os << AnsiRed(std::to_string(cycles.size())) << "\n";
    } else {
        os << cycles.size() << "\n";
    }
    os << "========================================\n\n";

    for (size_t index = 0; index < cycles.size(); ++index) {
        const auto& analysis = cycles[index];

        if (use_color) {
            os << AnsiRed("循环 #" + std::to_string(index + 1) + ":") << "\n";
        } else {
            os << "循环 #" << (index + 1) << ":\n";
        }
        os << "├─ 类型: " << analysis.cycle_type << "\n";
        os << "├─ 路径: ";
        if (use_color) {
            os << AnsiYellow(FormatCyclePath(analysis.cycle)) << "\n";
        } else {
            os << FormatCyclePath(analysis.cycle) << "\n";
        }
        os << "├─ 长度: ";
        if (use_color) {
            os << AnsiColor("36") << analysis.cycle.size() << " 个目标" << AnsiReset() << "\n";
        } else {
            os << analysis.cycle.size() << " 个目标\n";
        }

        if (!analysis.removable_dependencies.empty()) {
            os << "├─ 可安全移除的依赖:\n";
            for (size_t dep_index = 0; dep_index < analysis.removable_dependencies.size(); ++dep_index) {
                const auto& dep = analysis.removable_dependencies[dep_index];
                os << "   " << (dep_index + 1) << ". ";
                if (use_color) {
                    os << AnsiGreen(dep.from_target + " \xe2\x86\x92 " + dep.to_target);
                } else {
                    os << dep.from_target << " → " << dep.to_target;
                }
                if (!dep.reason.empty()) {
                    os << " (" << dep.reason << ")";
                }
                os << "\n";
            }
        }

        if (ShouldIncludeSuggestions(include_suggestions_, analysis.suggested_fixes)) {
            os << "└─ 修复建议:\n";
            for (size_t fix_index = 0; fix_index < analysis.suggested_fixes.size(); ++fix_index) {
                os << "   " << (fix_index + 1) << ". " << analysis.suggested_fixes[fix_index] << "\n";
            }
        } else {
            os << "└─ 无修复建议\n";
        }

        os << "\n";
    }
}

void OutputReport::GenerateCycleMarkdownReport(
    const std::vector<CycleAnalysis>& cycles,
    std::ostream& os) const {
    os << "# 循环依赖分析报告\n\n";
    os << "- **生成时间**: " << GetCurrentTimestamp() << "\n";
    os << "- **发现循环数量**: " << cycles.size() << "\n\n";

    if (cycles.empty()) {
        os << "未发现循环依赖\n";
        return;
    }

    os << "## 循环详情\n\n";
    for (size_t index = 0; index < cycles.size(); ++index) {
        const auto& analysis = cycles[index];
        os << "### 循环 #" << (index + 1) << "\n\n";
        os << "| 属性     | 值                                      |\n";
        os << "|----------|-----------------------------------------|\n";
        os << "| 类型     | `" << analysis.cycle_type << "`           |\n";
        os << "| 路径     | `" << FormatCyclePath(analysis.cycle) << "` |\n";
        os << "| 长度     | " << analysis.cycle.size() << " 个目标     |\n";
        os << "| 严重程度 | " << CycleSeverityToString(analysis.severity) << " |\n\n";

        if (!analysis.removable_dependencies.empty()) {
            os << "**可安全移除的依赖**:\n\n";
            os << "| 来源目标              | 目标依赖              | 原因                   | 置信度     |\n";
            os << "|-----------------------|-----------------------|------------------------|------------|\n";
            for (const auto& dep : analysis.removable_dependencies) {
                os << "| `" << dep.from_target << "` | `" << dep.to_target << "` | "
                   << dep.reason << " | " << ConfidenceLevelToString(dep.confidence) << " |\n";
            }
            os << "\n";
        }

        if (ShouldIncludeSuggestions(include_suggestions_, analysis.suggested_fixes)) {
            os << "**修复建议**:\n\n";
            for (const auto& fix : analysis.suggested_fixes) {
                os << "- " << fix << "\n";
            }
        }

        os << "\n";
    }
}

void OutputReport::GenerateCycleJsonReport(
    const std::vector<CycleAnalysis>& cycles,
    std::ostream& os) const {
    os << "{\n";
    os << "  \"report\": {\n";
    WriteJsonMetadata(os, "    ");
    os << "    \"timestamp\": \"" << EscapeJsonString(GetCurrentTimestamp()) << "\",\n";
    os << "    \"total_cycles\": " << cycles.size() << ",\n";
    os << "    \"cycles\": ";
    WriteJsonObjectArray(os, cycles, [this, &os, &cycles](const auto& analysis) {
        const size_t index = static_cast<size_t>(&analysis - cycles.data());
        os << "      {\n";
        os << "        \"id\": " << (index + 1) << ",\n";
        os << "        \"type\": \"" << CycleTypeToString(analysis.cycle_type) << "\",\n";
        os << "        \"length\": " << analysis.cycle.size() << ",\n";
        os << "        \"path\": ";
        WriteJsonStringArray(os, analysis.cycle, true, "          ");

        if (!analysis.removable_dependencies.empty()) {
            os << ",\n        \"removable_dependencies\": ";
            WriteJsonObjectArray(os, analysis.removable_dependencies, [this, &os](const auto& dep) {
                os << "          {\n";
                os << "            \"from\": \"" << EscapeJsonString(dep.from_target) << "\",\n";
                os << "            \"to\": \"" << EscapeJsonString(dep.to_target) << "\",\n";
                os << "            \"reason\": \"" << EscapeJsonString(dep.reason) << "\",\n";
                os << "            \"confidence\": \"" << ConfidenceLevelToString(dep.confidence) << "\"\n";
                os << "          }";
            });
        }

        if (ShouldIncludeSuggestions(include_suggestions_, analysis.suggested_fixes)) {
            os << ",\n        \"suggestions\": ";
            WriteJsonStringArray(os, analysis.suggested_fixes, true, "          ");
            os << "\n";
        } else {
            os << "\n";
        }

        os << "      }";
    });
    os << "\n";
    os << "  }\n";
    os << "}\n";
}

void OutputReport::GenerateCycleHtmlReport(
    const std::vector<CycleAnalysis>& cycles,
    std::ostream& os) const {
    const auto view = PrepareCycleReportView(cycles, include_suggestions_);

    WriteHtmlDocumentStart(os, "循环依赖分析报告");
    WriteHtmlHeader(os,
                    "循环依赖分析报告",
                    {{"生成时间", GetCurrentTimestamp()},
                     {"发现循环数量", std::to_string(cycles.size())}});

    // Table of contents
    WriteHtmlTableOfContents(os,
        {{"overview", "概览"},
         {"cycles-detail", "循环详情"}});

    // Severity dashboard
    int critical_count = 0;
    int high_count = 0;
    int medium_count = 0;
    int low_count = 0;
    for (const auto& c : cycles) {
        switch (c.severity) {
            case CycleSeverity::CRITICAL: ++critical_count; break;
            case CycleSeverity::HIGH:     ++high_count; break;
            case CycleSeverity::MEDIUM:   ++medium_count; break;
            case CycleSeverity::LOW:      ++low_count; break;
        }
    }
    WriteHtmlSeverityDashboard(os, critical_count, high_count, medium_count, low_count, 0);

    os << "  <section id=\"overview\" class=\"panel\">\n";
    os << "    <div class=\"panel-header\">\n";
    os << "      <h2>概览</h2>\n";
    os << "      <p>从循环数量、可删除边数和复杂度角度快速评估问题规模。</p>\n";
    os << "    </div>\n";
    os << "    <div class=\"metric-grid\">\n";
    WriteHtmlMetricCard(os, "循环数量", std::to_string(cycles.size()), "danger");
    WriteHtmlMetricCard(os, "可移除依赖", std::to_string(view.total_removable_dependencies), "success");
    const size_t longest_cycle_length = cycles.empty()
        ? 0
        : std::max_element(
              cycles.begin(),
              cycles.end(),
              [](const CycleAnalysis& lhs, const CycleAnalysis& rhs) {
                  return lhs.cycle.size() < rhs.cycle.size();
              })->cycle.size();
    WriteHtmlMetricCard(os, "最长循环", std::to_string(longest_cycle_length));
    os << "    </div>\n";
    os << "  </section>\n";

    if (cycles.empty()) {
        os << "  <section class=\"panel empty-state\">\n";
        os << "    <h2>没有发现循环依赖</h2>\n";
        os << "    <p>当前工作区未检测到循环链路。</p>\n";
        os << "  </section>\n";
        WriteHtmlDocumentEnd(os);
        return;
    }

    os << "  <section id=\"cycles-detail\" class=\"panel\">\n";
    os << "    <div class=\"panel-header panel-header-inline\">\n";
    os << "      <div>\n";
    os << "        <h2>循环详情</h2>\n";
    os << "        <p>按循环类型、路径和修复建议浏览具体问题。</p>\n";
    os << "      </div>\n";
    os << "      <label class=\"search-box\">\n";
    os << "        <span>搜索</span>\n";
    os << "        <input id=\"cycle-search\" type=\"search\" placeholder=\"输入 target / type / suggestion\" oninput=\"filterCycles()\">\n";
    os << "      </label>\n";
    os << "    </div>\n";

    for (size_t index = 0; index < cycles.size(); ++index) {
        const auto& analysis = cycles[index];
        const auto& item_view = view.items[index];
        const std::string& cycle_type = item_view.type;
        const std::string& path = item_view.path;

        os << "    <details class=\"group-card cycle-card\" data-search=\""
           << EscapeHtmlString(cycle_type) << " " << EscapeHtmlString(path);
        for (const auto& fix : analysis.suggested_fixes) {
            os << " " << EscapeHtmlString(fix);
        }
        os << "\" open>\n";
        os << "      <summary>\n";
        os << "        <div>\n";
        os << "          <strong>循环 #" << (index + 1) << "</strong>\n";
        os << "          <span class=\"muted\">" << EscapeHtmlString(cycle_type) << " · "
           << analysis.cycle.size() << " 个目标</span>\n";
        os << "        </div>\n";
        os << "        <span class=\"chip chip-danger\">Cycle</span>\n";
        os << "      </summary>\n";
        os << "      <div class=\"stack-list\">\n";
        os << "        <article class=\"item-card\">\n";
        os << "          <div class=\"item-main\">\n";
        os << "            <h3>依赖路径</h3>\n";
        os << "            <p class=\"path-block\">" << EscapeHtmlString(path) << "</p>\n";
        os << "          </div>\n";
        os << "        </article>\n";

        if (!analysis.removable_dependencies.empty()) {
            os << "        <article class=\"item-card tone-success\">\n";
            os << "          <div class=\"item-main\">\n";
            os << "            <h3>可安全移除的依赖</h3>\n";
            os << "            <div class=\"pill-list\">\n";
            for (const auto& dep : analysis.removable_dependencies) {
                os << "              <span class=\"pill\">"
                   << EscapeHtmlString(dep.from_target + " → " + dep.to_target);
                if (!dep.reason.empty()) {
                    os << " · " << EscapeHtmlString(dep.reason);
                }
                os << "</span>\n";
            }
            os << "            </div>\n";
            os << "          </div>\n";
            os << "        </article>\n";
        }

        if (item_view.show_suggestions) {
            os << "        <article class=\"item-card tone-warning\">\n";
            os << "          <div class=\"item-main\">\n";
            os << "            <h3>修复建议</h3>\n";
            os << "            <ul class=\"bullet-list\">\n";
            for (const auto& fix : analysis.suggested_fixes) {
                os << "              <li>" << EscapeHtmlString(fix) << "</li>\n";
            }
            os << "            </ul>\n";
            os << "          </div>\n";
            os << "        </article>\n";
        }

        os << "      </div>\n";
        os << "    </details>\n";
    }
    os << "  </section>\n";

    os << "  <script>\n";
    os << "    function filterCycles() {\n";
    os << "      const query = document.getElementById('cycle-search').value.toLowerCase();\n";
    os << "      document.querySelectorAll('.cycle-card').forEach((card) => {\n";
    os << "        const haystack = (card.dataset.search || '').toLowerCase();\n";
    os << "        card.style.display = !query || haystack.includes(query) ? '' : 'none';\n";
    os << "      });\n";
    os << "    }\n";
    os << "  </script>\n";
    WriteHtmlDocumentEnd(os);
}

void OutputReport::GenerateBuildTimeConsoleReport(
    const bazel_analyzer::AnalysisResult& result,
    std::ostream& os) const {
    const auto phase_rows = CollectBuildTimePhaseRows(result);

    os << "========================================\n";
    os << "   构建耗时分析报告\n";
    os << "   生成时间: " << GetCurrentTimestamp() << "\n";
    os << "   状态: " << (result.success ? "成功" : "失败") << "\n";
    os << "========================================\n\n";

    if (!result.success) {
        os << "错误信息: " << result.error_message << "\n";
        return;
    }

    os << "摘要:\n";
    os << "- 总构建耗时: " << FormatDuration(result.stats.total_duration) << "\n";
    os << "- Profile 生成耗时: " << FormatDuration(result.generation_time) << "\n";
    os << "- 分析耗时: " << FormatDuration(result.analysis_time) << "\n\n";

    os << "阶段统计:\n";
    for (const auto& row : phase_rows) {
        os << "- " << row.label << ": " << FormatDuration(row.duration) << "\n";
    }
    os << "\n";

    os << "关键路径:\n";
    if (result.critical_paths.empty()) {
        os << "- 无关键路径数据\n";
    } else {
        for (size_t index = 0; index < result.critical_paths.size(); ++index) {
            const auto& path = result.critical_paths[index];
            os << (index + 1) << ". " << path.event_name << " ["
               << (path.rule_type.empty() ? "unknown" : path.rule_type) << "] - "
               << FormatDuration(path.cumulative_duration) << "\n";
            if (!path.path.empty()) {
                os << "   路径: " << JoinPath(path.path, " -> ") << "\n";
            }
        }
    }
    os << "\n";

    os << "优化建议:\n";
    if (result.suggestions.empty()) {
        os << "- 无优化建议\n";
    } else {
        size_t index = 0;
        WriteBuildTimeSuggestions(result, [&](const auto& suggestion) {
            os << (index + 1) << ". [" << SeverityToString(suggestion.severity) << "] "
               << suggestion.issue << "\n";
            if (!suggestion.suggestion.empty()) {
                os << "   建议: " << suggestion.suggestion << "\n";
            }
            if (!suggestion.affected_targets.empty()) {
                os << "   影响目标: " << JoinTargetsPlain(suggestion.affected_targets) << "\n";
            }
            ++index;
        });
    }

    const auto artifacts = CollectArtifacts(result);
    if (!artifacts.empty()) {
        os << "\n导出文件:\n";
        WriteArtifacts(artifacts, [&](const auto& artifact) {
            const auto& [name, path] = artifact;
            os << "- " << name << ": " << path << "\n";
        });
    }
}

void OutputReport::GenerateBuildTimeMarkdownReport(
    const bazel_analyzer::AnalysisResult& result,
    std::ostream& os) const {
    const auto phase_rows = CollectBuildTimePhaseRows(result);

    os << "# 构建耗时分析报告\n\n";
    os << "- **生成时间**: " << GetCurrentTimestamp() << "\n";
    os << "- **状态**: " << (result.success ? "成功" : "失败") << "\n\n";

    if (!result.success) {
        os << "## 错误信息\n\n";
        os << result.error_message << "\n";
        return;
    }

    os << "## 摘要\n\n";
    os << "- **总构建耗时**: " << FormatDuration(result.stats.total_duration) << "\n";
    os << "- **Profile 生成耗时**: " << FormatDuration(result.generation_time) << "\n";
    os << "- **分析耗时**: " << FormatDuration(result.analysis_time) << "\n\n";

    os << "## 阶段统计\n\n";
    os << "| 阶段      | 耗时                 |\n";
    os << "|-----------|----------------------|\n";
    for (const auto& row : phase_rows) {
        os << "| " << row.label << " | " << FormatDuration(row.duration) << " |\n";
    }
    os << "\n";

    os << "## 关键路径\n\n";
    if (result.critical_paths.empty()) {
        os << "- 无关键路径数据\n";
    } else {
        for (const auto& path : result.critical_paths) {
            os << "- **" << path.event_name << "** ("
               << (path.rule_type.empty() ? "unknown" : path.rule_type) << ") - "
               << FormatDuration(path.cumulative_duration) << "\n";
            if (!path.path.empty()) {
                os << "  - 路径: `" << JoinPath(path.path, " -> ") << "`\n";
            }
        }
    }
    os << "\n";

    os << "## 优化建议\n\n";
    if (result.suggestions.empty()) {
        os << "- 无优化建议\n";
    } else {
        WriteBuildTimeSuggestions(result, [&](const auto& suggestion) {
            os << "- **[" << SeverityToString(suggestion.severity) << "] " << suggestion.issue << "**\n";
            if (!suggestion.suggestion.empty()) {
                os << "  - 建议: " << suggestion.suggestion << "\n";
            }
            if (!suggestion.affected_targets.empty()) {
                os << "  - 影响目标: " << JoinTargetsMarkdown(suggestion.affected_targets) << "\n";
            }
        });
    }

    const auto artifacts = CollectArtifacts(result);
    if (!artifacts.empty()) {
        os << "\n## 导出文件\n\n";
        WriteArtifacts(artifacts, [&](const auto& artifact) {
            const auto& [name, path] = artifact;
            os << "- **" << name << "**: `" << path << "`\n";
        });
    }
}

void OutputReport::GenerateBuildTimeJsonReport(
    const bazel_analyzer::AnalysisResult& result,
    std::ostream& os) const {
    const auto artifacts = CollectArtifacts(result);
    const auto phase_rows = CollectBuildTimePhaseRows(result);

    os << "{\n";
    os << "  \"build_time_report\": {\n";
    WriteJsonMetadata(os, "    ");
    os << "    \"timestamp\": \"" << EscapeJsonString(GetCurrentTimestamp()) << "\",\n";
    os << "    \"success\": " << (result.success ? "true" : "false") << ",\n";
    os << "    \"error_message\": \"" << EscapeJsonString(result.error_message) << "\"";

    if (!result.success) {
        os << "\n  }\n";
        os << "}\n";
        return;
    }

    os << ",\n    \"summary\": {\n";
    os << "      \"total_duration_seconds\": " << ToSeconds(result.stats.total_duration) << ",\n";
    os << "      \"generation_time_seconds\": " << ToSeconds(result.generation_time) << ",\n";
    os << "      \"analysis_time_seconds\": " << ToSeconds(result.analysis_time) << "\n";
    os << "    },\n";
    WriteBuildTimePhaseStatsJson(os, phase_rows);
    os << "    \"critical_paths\": ";
    WriteJsonObjectArray(os, result.critical_paths, [this, &os](const auto& path) {
        os << "      {\n";
        os << "        \"event_name\": \"" << EscapeJsonString(path.event_name) << "\",\n";
        os << "        \"rule_type\": \"" << EscapeJsonString(path.rule_type) << "\",\n";
        os << "        \"cumulative_duration_seconds\": " << ToSeconds(path.cumulative_duration) << ",\n";
        os << "        \"path\": ";
        WriteJsonStringArray(os, path.path, false);
        os << "\n";
        os << "      }";
    });
    os << ",\n";
    os << "    \"suggestions\": ";
    WriteJsonObjectArray(os, result.suggestions, [this, &os](const auto& suggestion) {
        os << "      {\n";
        os << "        \"issue\": \"" << EscapeJsonString(suggestion.issue) << "\",\n";
        os << "        \"suggestion\": \"" << EscapeJsonString(suggestion.suggestion) << "\",\n";
        os << "        \"severity\": \"" << SeverityToString(suggestion.severity) << "\",\n";
        os << "        \"estimated_improvement\": " << suggestion.estimated_improvement << ",\n";
        os << "        \"affected_targets\": ";
        WriteJsonStringArray(os, suggestion.affected_targets, false);
        os << "\n";
        os << "      }";
    });
    os << ",\n";
    os << "    \"artifacts\": ";
    WriteJsonStringMap(os, artifacts, [this](const std::string& value) {
        return EscapeJsonString(value);
    });
    os << "\n";
    os << "  }\n";
    os << "}\n";
}

void OutputReport::GenerateBuildTimeHtmlReport(
    const bazel_analyzer::AnalysisResult& result,
    std::ostream& os) const {
    const auto artifacts = CollectArtifacts(result);
    const auto phase_rows = CollectBuildTimePhaseRows(result);

    WriteHtmlDocumentStart(os, "构建耗时分析报告");
    WriteHtmlHeader(os,
                    "构建耗时分析报告",
                    {{"生成时间", GetCurrentTimestamp()},
                     {"状态", result.success ? "成功" : "失败"}});

    if (!result.success) {
        os << "  <section class=\"panel empty-state\">\n";
        os << "    <h2>分析失败</h2>\n";
        os << "    <p>" << EscapeHtmlString(result.error_message) << "</p>\n";
        os << "  </section>\n";
        WriteHtmlDocumentEnd(os);
        return;
    }

    os << "  <section class=\"panel\">\n";
    os << "    <div class=\"panel-header\">\n";
    os << "      <h2>摘要</h2>\n";
    os << "      <p>用卡片快速浏览构建总耗时与分析阶段表现。</p>\n";
    os << "    </div>\n";
    os << "    <div class=\"metric-grid\">\n";
    WriteHtmlMetricCard(os, "总构建耗时", FormatDuration(result.stats.total_duration), "danger");
    WriteHtmlMetricCard(os, "Profile 生成", FormatDuration(result.generation_time));
    WriteHtmlMetricCard(os, "分析耗时", FormatDuration(result.analysis_time));
    WriteHtmlMetricCard(os, "关键路径数", std::to_string(result.critical_paths.size()));
    os << "    </div>\n";
    os << "  </section>\n";

    os << "  <section class=\"panel\">\n";
    os << "    <div class=\"panel-header\">\n";
    os << "      <h2>阶段统计</h2>\n";
    os << "      <p>展示 loading / analysis / execution / vfs / other 五类阶段耗时。</p>\n";
    os << "    </div>\n";
    os << "    <div class=\"metric-grid\">\n";
    for (const auto& row : phase_rows) {
        WriteHtmlMetricCard(
            os,
            row.label,
            FormatDuration(row.duration),
            std::string(row.label) == "execution" ? "warning" : "default");
    }
    os << "    </div>\n";
    os << "  </section>\n";

    os << "  <section class=\"panel two-column-layout\">\n";
    os << "    <div>\n";
    os << "      <div class=\"panel-header panel-header-inline\">\n";
    os << "        <div>\n";
    os << "          <h2>关键路径</h2>\n";
    os << "          <p>定位最慢链路，帮助识别拖慢构建的核心目标。</p>\n";
    os << "        </div>\n";
    os << "      </div>\n";
    if (result.critical_paths.empty()) {
        os << "      <div class=\"empty-mini\">无关键路径数据</div>\n";
    } else {
        os << "      <div class=\"stack-list\">\n";
        for (const auto& path : result.critical_paths) {
            os << "        <article class=\"item-card tone-warning\">\n";
            os << "          <div class=\"item-main\">\n";
            os << "            <h3>" << EscapeHtmlString(path.event_name) << "</h3>\n";
            os << "            <p>规则类型: "
               << EscapeHtmlString(path.rule_type.empty() ? "unknown" : path.rule_type)
               << " · 耗时: " << EscapeHtmlString(FormatDuration(path.cumulative_duration)) << "</p>\n";
            if (!path.path.empty()) {
                os << "            <p class=\"path-block\">"
                   << EscapeHtmlString(JoinPath(path.path, " → ")) << "</p>\n";
            }
            os << "          </div>\n";
            os << "        </article>\n";
        }
        os << "      </div>\n";
    }
    os << "    </div>\n";

    os << "    <div>\n";
    os << "      <div class=\"panel-header panel-header-inline\">\n";
    os << "        <div>\n";
    os << "          <h2>优化建议</h2>\n";
    os << "          <p>按严重程度浏览建议，并查看受影响目标。</p>\n";
    os << "        </div>\n";
    os << "      </div>\n";
    if (result.suggestions.empty()) {
        os << "      <div class=\"empty-mini\">无优化建议</div>\n";
    } else {
        os << "      <div class=\"stack-list\">\n";
        WriteBuildTimeSuggestions(result, [&](const auto& suggestion) {
            const std::string tone = SeverityTone(suggestion.severity);

            os << "        <article class=\"item-card tone-" << tone << "\">\n";
            os << "          <div class=\"item-main\">\n";
            os << "            <h3>" << EscapeHtmlString(suggestion.issue) << "</h3>\n";
            if (!suggestion.suggestion.empty()) {
                os << "            <p>" << EscapeHtmlString(suggestion.suggestion) << "</p>\n";
            }
            if (!suggestion.affected_targets.empty()) {
                os << "            <div class=\"pill-list\">\n";
                for (const auto& target : suggestion.affected_targets) {
                    os << "              <span class=\"pill\">" << EscapeHtmlString(target) << "</span>\n";
                }
                os << "            </div>\n";
            }
            os << "          </div>\n";
            os << "          <div class=\"item-side\">\n";
            os << "            <span class=\"chip chip-" << tone << "\">"
               << EscapeHtmlString(SeverityToString(suggestion.severity)) << "</span>\n";
            os << "          </div>\n";
            os << "        </article>\n";
        });
        os << "      </div>\n";
    }
    os << "    </div>\n";
    os << "  </section>\n";

    if (!artifacts.empty()) {
        os << "  <section class=\"panel\">\n";
        os << "    <div class=\"panel-header\">\n";
        os << "      <h2>导出文件</h2>\n";
        os << "      <p>展示分析过程额外生成的报告与中间产物。</p>\n";
        os << "    </div>\n";
        os << "    <div class=\"stack-list\">\n";
        WriteArtifacts(artifacts, [&](const auto& artifact) {
            const auto& [name, path] = artifact;
            os << "      <article class=\"item-card\">\n";
            os << "        <div class=\"item-main\">\n";
            os << "          <h3>" << EscapeHtmlString(name) << "</h3>\n";
            os << "          <p class=\"path-block\">" << EscapeHtmlString(path) << "</p>\n";
            os << "        </div>\n";
            os << "        <div class=\"item-side\"><span class=\"chip\">Artifact</span></div>\n";
            os << "      </article>\n";
        });
        os << "    </div>\n";
        os << "  </section>\n";
    }

    WriteHtmlDocumentEnd(os);
}

void OutputReport::WriteHtmlDocumentStart(std::ostream& os, const std::string& title) const {
    os << "<!DOCTYPE html>\n";
    os << "<html lang=\"zh-CN\">\n";
    os << "<head>\n";
    os << "  <meta charset=\"UTF-8\">\n";
    os << "  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n";
    os << "  <title>" << EscapeHtmlString(title) << "</title>\n";
    os << "  <style>\n";
    os << "    :root { color-scheme: light dark; --bg:#0b1020; --panel:#121a2b; --panel-soft:#19233a; --text:#e7ecf7; --muted:#9fb0cf; --border:#2a3550; --accent:#6ea8fe; --success:#34d399; --warning:#fbbf24; --danger:#f87171; --shadow:0 18px 40px rgba(0,0,0,.24); }\n";
    os << "    * { box-sizing:border-box; }\n";
    os << "    body { margin:0; font-family:Inter, ui-sans-serif, system-ui, -apple-system, BlinkMacSystemFont, 'Segoe UI', sans-serif; background:linear-gradient(180deg,#0b1020 0%,#101729 100%); color:var(--text); }\n";
    os << "    .page { max-width:1180px; margin:0 auto; padding:32px 20px 48px; }\n";
    os << "    .hero { padding:28px; border:1px solid rgba(255,255,255,.08); background:linear-gradient(135deg, rgba(110,168,254,.18), rgba(16,23,41,.88)); border-radius:24px; box-shadow:var(--shadow); margin-bottom:20px; }\n";
    os << "    .hero h1 { margin:0 0 8px; font-size:32px; line-height:1.2; }\n";
    os << "    .hero-meta { display:flex; flex-wrap:wrap; gap:12px; margin-top:16px; }\n";
    os << "    .hero-meta .chip { background:rgba(255,255,255,.06); }\n";
    os << "    .panel { background:rgba(18,26,43,.92); border:1px solid var(--border); border-radius:20px; padding:22px; box-shadow:var(--shadow); margin-bottom:18px; }\n";
    os << "    .panel-header { margin-bottom:16px; }\n";
    os << "    .panel-header h2 { margin:0 0 6px; font-size:22px; }\n";
    os << "    .panel-header p { margin:0; color:var(--muted); }\n";
    os << "    .panel-header-inline { display:flex; justify-content:space-between; align-items:flex-start; gap:16px; flex-wrap:wrap; }\n";
    os << "    .metric-grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(180px,1fr)); gap:14px; }\n";
    os << "    .metric-card { background:var(--panel-soft); border:1px solid var(--border); border-radius:18px; padding:18px; min-height:120px; }\n";
    os << "    .metric-card .label { color:var(--muted); font-size:13px; letter-spacing:.04em; text-transform:uppercase; }\n";
    os << "    .metric-card .value { margin-top:10px; font-size:28px; font-weight:700; word-break:break-word; }\n";
    os << "    .metric-card.tone-success .value { color:var(--success); }\n";
    os << "    .metric-card.tone-warning .value { color:var(--warning); }\n";
    os << "    .metric-card.tone-danger .value { color:var(--danger); }\n";
    os << "    .group-card { border:1px solid var(--border); background:var(--panel-soft); border-radius:18px; margin-bottom:12px; overflow:hidden; }\n";
    os << "    .group-card summary { list-style:none; display:flex; justify-content:space-between; align-items:center; gap:12px; cursor:pointer; padding:18px 20px; }\n";
    os << "    .group-card summary::-webkit-details-marker { display:none; }\n";
    os << "    .stack-list { display:flex; flex-direction:column; gap:12px; padding:0 18px 18px; }\n";
    os << "    .item-card { display:flex; justify-content:space-between; gap:16px; align-items:flex-start; background:rgba(11,16,32,.55); border:1px solid rgba(255,255,255,.06); border-radius:16px; padding:16px; }\n";
    os << "    .item-card h3 { margin:0 0 8px; font-size:18px; }\n";
    os << "    .item-card p { margin:0; color:var(--muted); line-height:1.55; }\n";
    os << "    .item-card.tone-success { border-color:rgba(52,211,153,.28); }\n";
    os << "    .item-card.tone-warning { border-color:rgba(251,191,36,.28); }\n";
    os << "    .item-card.tone-danger { border-color:rgba(248,113,113,.28); }\n";
    os << "    .item-main { min-width:0; flex:1; }\n";
    os << "    .item-side { flex-shrink:0; }\n";
    os << "    .chip { display:inline-flex; align-items:center; gap:6px; border-radius:999px; padding:7px 12px; font-size:12px; font-weight:600; border:1px solid rgba(255,255,255,.08); color:var(--text); background:rgba(255,255,255,.04); }\n";
    os << "    .chip-success { color:var(--success); border-color:rgba(52,211,153,.3); }\n";
    os << "    .chip-warning { color:var(--warning); border-color:rgba(251,191,36,.3); }\n";
    os << "    .chip-danger { color:var(--danger); border-color:rgba(248,113,113,.3); }\n";
    os << "    .muted { color:var(--muted); display:block; margin-top:4px; }\n";
    os << "    .search-box { display:flex; flex-direction:column; gap:6px; color:var(--muted); min-width:260px; }\n";
    os << "    .search-box input { width:100%; background:#0b1020; color:var(--text); border:1px solid var(--border); border-radius:12px; padding:12px 14px; outline:none; }\n";
    os << "    .search-box input:focus { border-color:var(--accent); box-shadow:0 0 0 3px rgba(110,168,254,.18); }\n";
    os << "    .pill-list { display:flex; flex-wrap:wrap; gap:8px; margin-top:12px; }\n";
    os << "    .pill { display:inline-flex; padding:8px 12px; border-radius:999px; background:rgba(255,255,255,.06); color:var(--text); border:1px solid rgba(255,255,255,.08); font-size:13px; }\n";
    os << "    .bullet-list { margin:0; padding-left:18px; color:var(--muted); }\n";
    os << "    .bullet-list li { margin:6px 0; }\n";
    os << "    .path-block { margin-top:8px; padding:12px 14px; border-radius:12px; background:#0b1020; border:1px solid var(--border); color:#dbe7ff !important; font-family:ui-monospace,SFMono-Regular,Menlo,monospace; word-break:break-word; }\n";
    os << "    .two-column-layout { display:grid; grid-template-columns:repeat(auto-fit,minmax(320px,1fr)); gap:18px; }\n";
    os << "    .empty-state, .empty-mini { text-align:center; color:var(--muted); }\n";
    os << "    .empty-state h2 { color:var(--text); }\n";
    os << "    .toc { background:var(--panel-soft); border:1px solid var(--border); border-radius:16px; padding:18px 22px; margin-bottom:18px; }\n";
    os << "    .toc h3 { margin:0 0 10px; font-size:16px; color:var(--muted); text-transform:uppercase; letter-spacing:.06em; }\n";
    os << "    .toc ul { margin:0; padding-left:18px; }\n";
    os << "    .toc li { margin:5px 0; }\n";
    os << "    .toc a { color:var(--accent); text-decoration:none; }\n";
    os << "    .toc a:hover { text-decoration:underline; }\n";
    os << "    .severity-dashboard { display:grid; grid-template-columns:repeat(auto-fit,minmax(130px,1fr)); gap:12px; margin-bottom:18px; }\n";
    os << "    .severity-card { border-radius:14px; padding:14px 16px; text-align:center; border:1px solid var(--border); }\n";
    os << "    .severity-card .count { font-size:32px; font-weight:800; }\n";
    os << "    .severity-card .sev-label { font-size:12px; color:var(--muted); text-transform:uppercase; letter-spacing:.04em; margin-top:4px; }\n";
    os << "    .severity-card.sev-critical { background:rgba(220,38,38,.14); }\n";
    os << "    .severity-card.sev-critical .count { color:#fca5a5; }\n";
    os << "    .severity-card.sev-high { background:rgba(248,113,113,.12); }\n";
    os << "    .severity-card.sev-high .count { color:#f87171; }\n";
    os << "    .severity-card.sev-medium { background:rgba(251,191,36,.12); }\n";
    os << "    .severity-card.sev-medium .count { color:#fbbf24; }\n";
    os << "    .severity-card.sev-low { background:rgba(52,211,153,.12); }\n";
    os << "    .severity-card.sev-low .count { color:#34d399; }\n";
    os << "    .severity-card.sev-info { background:rgba(110,168,254,.10); }\n";
    os << "    .severity-card.sev-info .count { color:#6ea8fe; }\n";
    os << "    @media print {\n";
    os << "      body { background:#fff !important; color:#1a1a1a !important; }\n";
    os << "      .page { max-width:100%; padding:0; }\n";
    os << "      .hero { background:#f8f9fa !important; border:1px solid #ddd !important; box-shadow:none !important; }\n";
    os << "      .panel { box-shadow:none !important; border:1px solid #ccc !important; background:#fff !important; }\n";
    os << "      .metric-card, .group-card, .item-card { box-shadow:none !important; border:1px solid #ccc !important; background:#fff !important; }\n";
    os << "      .chip, .pill { border:1px solid #ccc !important; background:#f5f5f5 !important; color:#1a1a1a !important; }\n";
    os << "      .search-box { display:none !important; }\n";
    os << "      .toc { border:1px solid #ccc !important; background:#f8f9fa !important; }\n";
    os << "      .toc a { color:#1a1a1a !important; }\n";
    os << "      .severity-card { border:1px solid #ccc !important; background:#f8f9fa !important; }\n";
    os << "      .severity-card .count { color:#1a1a1a !important; }\n";
    os << "      .path-block { background:#f0f0f0 !important; border:1px solid #ccc !important; color:#1a1a1a !important; }\n";
    os << "      * { color-adjust:exact; -webkit-print-color-adjust:exact; print-color-adjust:exact; }\n";
    os << "    }\n";
    os << "    @media (max-width: 720px) { .page { padding:20px 14px 36px; } .hero h1 { font-size:26px; } .item-card { flex-direction:column; } }\n";
    os << "  </style>\n";
    os << "</head>\n";
    os << "<body>\n";
    os << "  <div class=\"page\">\n";
}

void OutputReport::WriteHtmlDocumentEnd(std::ostream& os) const {
    os << "  </div>\n";
    os << "</body>\n";
    os << "</html>\n";
}

void OutputReport::WriteHtmlHeader(
    std::ostream& os,
    const std::string& title,
    const std::vector<std::pair<std::string, std::string>>& meta_items) const {
    os << "  <section class=\"hero\">\n";
    os << "    <h1>" << EscapeHtmlString(title) << "</h1>\n";
    os << "    <p>静态 HTML 报告页，支持直接双击打开查看，不依赖额外前端运行环境。</p>\n";
    os << "    <div class=\"hero-meta\">\n";
    for (const auto& [label, value] : meta_items) {
        os << "      <span class=\"chip\"><strong>" << EscapeHtmlString(label) << ":</strong>&nbsp;"
           << EscapeHtmlString(value) << "</span>\n";
    }
    os << "    </div>\n";
    os << "  </section>\n";
}

void OutputReport::WriteHtmlMetricCard(
    std::ostream& os,
    const std::string& label,
    const std::string& value,
    const std::string& tone) const {
    os << "      <div class=\"metric-card";
    if (tone != "default") {
        os << " tone-" << tone;
    }
    os << "\">\n";
    os << "        <div class=\"label\">" << EscapeHtmlString(label) << "</div>\n";
    os << "        <div class=\"value\">" << EscapeHtmlString(value) << "</div>\n";
    os << "      </div>\n";
}

std::string OutputReport::FormatCyclePath(const std::vector<std::string>& cycle) const {
    size_t total = 0;
    for (const auto& s : cycle) total += s.size();
    total += (cycle.size() > 0 ? (cycle.size() - 1) * 4 : 0);
    std::string result;
    result.reserve(total);
    for (size_t index = 0; index < cycle.size(); ++index) {
        result += cycle[index];
        if (index + 1 < cycle.size()) {
            result += " \xe2\x86\x92 ";
        }
    }
    return result;
}

void OutputReport::WriteJsonStringArray(
    std::ostream& os,
    const std::vector<std::string>& values,
    bool multiline,
    const std::string& indent) const {
    if (!multiline) {
        os << "[";
        for (size_t index = 0; index < values.size(); ++index) {
            if (index > 0) {
                os << ", ";
            }
            os << "\"" << EscapeJsonString(values[index]) << "\"";
        }
        os << "]";
        return;
    }

    os << "[\n";
    for (size_t index = 0; index < values.size(); ++index) {
        os << indent << "\"" << EscapeJsonString(values[index]) << "\"";
        if (index + 1 < values.size()) {
            os << ",";
        }
        os << "\n";
    }
    os << indent.substr(0, indent.size() >= 2 ? indent.size() - 2 : 0) << "]";
}

std::string OutputReport::FormatDuration(std::chrono::microseconds duration) const {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(3) << ToSeconds(duration) << "s";
    return ss.str();
}

std::string OutputReport::ConfidenceLevelToString(ConfidenceLevel level) const {
    switch (level) {
        case ConfidenceLevel::HIGH:
            return "高";
        case ConfidenceLevel::MEDIUM:
            return "中";
        case ConfidenceLevel::LOW:
            return "低";
    }

    return "未知";
}

std::string OutputReport::SeverityToString(
    bazel_analyzer::OptimizationSuggestion::Severity severity) const {
    switch (severity) {
        case bazel_analyzer::OptimizationSuggestion::Severity::HIGH:
            return "HIGH";
        case bazel_analyzer::OptimizationSuggestion::Severity::MEDIUM:
            return "MEDIUM";
        case bazel_analyzer::OptimizationSuggestion::Severity::LOW:
            return "LOW";
    }

    return "UNKNOWN";
}

std::string OutputReport::EscapeJsonString(const std::string& str) const {
    std::string result;
    result.reserve(str.size());

    for (char c : str) {
        switch (c) {
            case '"':
                result += "\\\"";
                break;
            case '\\':
                result += "\\\\";
                break;
            case '\b':
                result += "\\b";
                break;
            case '\f':
                result += "\\f";
                break;
            case '\n':
                result += "\\n";
                break;
            case '\r':
                result += "\\r";
                break;
            case '\t':
                result += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char escaped[7];
                    std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned char>(c));
                    result += escaped;
                } else {
                    result += c;
                }
                break;
        }
    }

    return result;
}

std::string OutputReport::EscapeHtmlString(const std::string& str) const {
    std::string result;
    result.reserve(str.size());

    for (char c : str) {
        switch (c) {
            case '&':
                result += "&amp;";
                break;
            case '<':
                result += "&lt;";
                break;
            case '>':
                result += "&gt;";
                break;
            case '"':
                result += "&quot;";
                break;
            case '\'':
                result += "&#39;";
                break;
            default:
                result += c;
                break;
        }
    }

    return result;
}

std::string OutputReport::GetCurrentTimestamp() const {
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
#ifdef _WIN32
    localtime_s(&local_time, &now);
#else
    localtime_r(&now, &local_time);
#endif

    std::ostringstream ss;
    ss << std::put_time(&local_time, "%Y-%m-%d %H:%M:%S");
    return ss.str();
}

std::string OutputReport::GetCurrentTimestampISO8601() const {
    std::time_t now = std::time(nullptr);
    std::tm utc_time{};
#ifdef _WIN32
    gmtime_s(&utc_time, &now);
#else
    gmtime_r(&now, &utc_time);
#endif

    std::ostringstream ss;
    ss << std::put_time(&utc_time, "%Y-%m-%dT%H:%M:%SZ");
    return ss.str();
}

// --- CSV / DOT / ANSI helpers ---

std::string OutputReport::EscapeCsvField(const std::string& str) const {
    if (str.find_first_of(",\"\n\r") == std::string::npos) {
        return str;
    }
    std::string result;
    result.reserve(str.size() + 4);  // quotes + potential escapes
    result += '"';
    for (char c : str) {
        if (c == '"') {
            result += "\"\"";
        } else {
            result += c;
        }
    }
    result += '"';
    return result;
}

std::string OutputReport::EscapeDotId(const std::string& str) const {
    std::string result;
    result.reserve(str.size());
    for (char c : str) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
            result += c;
        } else {
            result += '_';
        }
    }
    return result;
}

void OutputReport::WriteJsonMetadata(std::ostream& os, const std::string& indent) const {
    os << indent << "\"tool_version\": \"" << kToolVersion << "\",\n";
    os << indent << "\"generated_at\": \"" << GetCurrentTimestampISO8601() << "\",\n";
    if (analysis_duration_ms_.count() > 0) {
        os << indent << "\"analysis_duration_ms\": " << analysis_duration_ms_.count() << ",\n";
    }
}

std::string OutputReport::RenderCycleDotReport(
    const std::vector<CycleAnalysis>& cycles) const {
    std::ostringstream os;
    os << "digraph cycles {\n";
    os << "  rankdir=LR;\n";
    os << "  node [shape=box, style=filled, fillcolor=lightyellow];\n";
    os << "  edge [color=red, penwidth=2];\n\n";

    for (const auto& analysis : cycles) {
        const auto& cycle = analysis.cycle;
        for (size_t i = 0; i < cycle.size(); ++i) {
            const std::string from_id = EscapeDotId(cycle[i]);
            const std::string to_id = EscapeDotId(cycle[(i + 1) % cycle.size()]);
            os << "  \"" << EscapeDotId(cycle[i]) << "\" -> \"" << to_id << "\";\n";
        }
    }

    os << "}\n";
    return os.str();
}

std::string OutputReport::RenderUnusedDepsDotReport(
    const std::vector<RemovableDependency>& unused_dependencies) const {
    std::ostringstream os;
    os << "digraph unused_deps {\n";
    os << "  rankdir=LR;\n";
    os << "  node [shape=box];\n";
    os << "  edge [style=dashed, color=gray];\n\n";

    for (const auto& dep : unused_dependencies) {
        os << "  \"" << EscapeDotId(dep.from_target) << "\" -> \""
           << EscapeDotId(dep.to_target) << "\" [label=\""
           << EscapeDotId(dep.reason) << "\"];\n";
    }

    os << "}\n";
    return os.str();
}

std::string OutputReport::RenderUnusedDepsCsvReport(
    const std::vector<RemovableDependency>& unused_dependencies) const {
    std::ostringstream os;
    os << "from_target,to_target,reason,confidence\n";
    for (const auto& dep : unused_dependencies) {
        os << EscapeCsvField(dep.from_target) << ","
           << EscapeCsvField(dep.to_target) << ","
           << EscapeCsvField(dep.reason) << ","
           << EscapeCsvField(ConfidenceLevelToString(dep.confidence)) << "\n";
    }
    return os.str();
}

// --- ANSI color helpers ---

bool OutputReport::IsTerminalOutput(const std::ostream& os) {
    if (&os != &std::cout) {
        return false;
    }
#ifdef _WIN32
    return true; // simplified check
#else
    return isatty(fileno(stdout)) != 0;
#endif
}

std::string OutputReport::AnsiColor(const std::string& code) {
    return "\033[" + code + "m";
}

std::string OutputReport::AnsiReset() {
    return "\033[0m";
}

std::string OutputReport::AnsiBold(const std::string& text) {
    return "\033[1m" + text + "\033[0m";
}

std::string OutputReport::AnsiGreen(const std::string& text) {
    return "\033[32m" + text + "\033[0m";
}

std::string OutputReport::AnsiYellow(const std::string& text) {
    return "\033[33m" + text + "\033[0m";
}

std::string OutputReport::AnsiRed(const std::string& text) {
    return "\033[31m" + text + "\033[0m";
}

// ---------------------------------------------------------------------------
// SARIF v2.1.0 Report
// ---------------------------------------------------------------------------

std::string OutputReport::RenderSarifReport(
    const std::vector<CycleAnalysis>& cycles,
    const std::vector<RemovableDependency>& unused) const {
    std::ostringstream os;
    GenerateSarifReport(cycles, unused, os);
    return os.str();
}

void OutputReport::GenerateSarifReport(
    const std::vector<CycleAnalysis>& cycles,
    const std::vector<RemovableDependency>& unused,
    std::ostream& os) const {
    os << "{\n";
    os << "  \"$schema\": \"https://raw.githubusercontent.com/oasis-tcs/sarif-spec/main/sarif-2.1/schema/sarif-schema-2.1.0.json\",\n";
    os << "  \"version\": \"2.1.0\",\n";
    os << "  \"runs\": [\n";
    os << "    {\n";

    // ---- Tool info ----
    os << "      \"tool\": {\n";
    os << "        \"driver\": {\n";
    os << "          \"name\": \"bazel-deps-checker\",\n";
    os << "          \"version\": \"" << kToolVersion << "\",\n";
    os << "          \"semanticVersion\": \"" << kToolVersion << "\",\n";
    os << "          \"informationUri\": \"https://github.com/bazel-deps-checker\",\n";
    os << "          \"rules\": [\n";

    // Rule for unused dependency
    os << "            {\n";
    os << "              \"id\": \"unused-dependency\",\n";
    os << "              \"name\": \"UnusedDependency\",\n";
    os << "              \"shortDescription\": {\n";
    os << "                \"text\": \"Unused dependency detected\"\n";
    os << "              },\n";
    os << "              \"fullDescription\": {\n";
    os << "                \"text\": \"A dependency declared in a BUILD file is not actually used by the target's source files. Removing it can improve build times and reduce maintenance burden.\"\n";
    os << "              },\n";
    os << "              \"defaultConfiguration\": {\n";
    os << "                \"level\": \"warning\"\n";
    os << "              },\n";
    os << "              \"properties\": {\n";
    os << "                \"tags\": [\"maintainability\", \"dependency\"]\n";
    os << "              }\n";
    os << "            }";

    // Rule for cyclic dependency
    os << ",\n";
    os << "            {\n";
    os << "              \"id\": \"cyclic-dependency\",\n";
    os << "              \"name\": \"CyclicDependency\",\n";
    os << "              \"shortDescription\": {\n";
    os << "                \"text\": \"Cyclic dependency detected\"\n";
    os << "              },\n";
    os << "              \"fullDescription\": {\n";
    os << "                \"text\": \"A cycle exists in the dependency graph. Cycles prevent Bazel from correctly parallelizing builds and can cause non-deterministic build failures.\"\n";
    os << "              },\n";
    os << "              \"defaultConfiguration\": {\n";
    os << "                \"level\": \"error\"\n";
    os << "              },\n";
    os << "              \"properties\": {\n";
    os << "                \"tags\": [\"correctness\", \"dependency\", \"cycle\"]\n";
    os << "              }\n";
    os << "            }\n";

    os << "          ]\n";  // rules
    os << "        }\n";     // driver
    os << "      },\n";     // tool

    // ---- Results ----
    os << "      \"results\": [\n";

    bool first_result = true;

    // Emit cycle results
    for (const auto& cycle : cycles) {
        if (!first_result) {
            os << ",\n";
        }
        first_result = false;

        const std::string cycle_path = BuildCyclePath(cycle.cycle);
        const std::string location_uri =
            cycle.cycle.empty() ? "BUILD" : "BUILD.bazel";

        os << "        {\n";
        os << "          \"ruleId\": \"cyclic-dependency\",\n";
        os << "          \"ruleIndex\": 1,\n";
        os << "          \"level\": \"error\",\n";
        os << "          \"message\": {\n";
        os << "            \"text\": \"Cyclic dependency detected: " << EscapeJsonString(cycle_path) << "\"\n";
        os << "          },\n";

        // Locations - point to the BUILD file of the first target in the cycle
        os << "          \"locations\": [\n";
        os << "            {\n";
        os << "              \"physicalLocation\": {\n";
        os << "                \"artifactLocation\": {\n";
        os << "                  \"uri\": \"" << EscapeJsonString(location_uri) << "\"\n";
        os << "                },\n";
        os << "                \"region\": {\n";
        os << "                  \"startLine\": 1\n";
        os << "                }\n";
        os << "              }\n";
        os << "            }\n";
        os << "          ],\n";

        // Related locations for all cycle members
        if (!cycle.cycle.empty()) {
            os << "          \"relatedLocations\": [\n";
            for (size_t i = 0; i < cycle.cycle.size(); ++i) {
                if (i > 0) {
                    os << ",\n";
                }
                os << "            {\n";
                os << "              \"message\": {\n";
                os << "                \"text\": \"" << EscapeJsonString(cycle.cycle[i]) << "\"\n";
                os << "              },\n";
                os << "              \"physicalLocation\": {\n";
                os << "                \"artifactLocation\": {\n";
                os << "                  \"uri\": \"" << EscapeJsonString(cycle.cycle[i]) << "/BUILD.bazel\"\n";
                os << "                }\n";
                os << "              }\n";
                os << "            }";
            }
            os << "\n          ],\n";
        }

        // Fingerprints for deduplication
        os << "          \"fingerprints\": {\n";
        os << "            \"primaryLocationLineHash\": \"" << ComputeSarifFingerprint("cyclic-dependency", cycle_path, location_uri) << "\"\n";
        os << "          },\n";

        // Additional properties
        os << "          \"properties\": {\n";
        os << "            \"cycleType\": \"" << EscapeJsonString(CycleTypeToString(cycle.cycle_type)) << "\",\n";
        os << "            \"cycleLength\": " << cycle.cycle.size() << ",\n";
        os << "            \"severity\": \"" << CycleSeverityToString(cycle.severity) << "\"\n";
        os << "          }\n";

        os << "        }";
    }

    // Emit unused dependency results
    for (const auto& dep : unused) {
        if (!first_result) {
            os << ",\n";
        }
        first_result = false;

        const std::string location_uri = "BUILD.bazel";
        const std::string message = dep.from_target + " -> " + dep.to_target +
                                    (dep.reason.empty() ? "" : " (" + dep.reason + ")");

        os << "        {\n";
        os << "          \"ruleId\": \"unused-dependency\",\n";
        os << "          \"ruleIndex\": 0,\n";
        os << "          \"level\": \"" << (dep.confidence == ConfidenceLevel::HIGH ? "warning" : "note") << "\",\n";
        os << "          \"message\": {\n";
        os << "            \"text\": \"Unused dependency: " << EscapeJsonString(message) << "\"\n";
        os << "          },\n";

        os << "          \"locations\": [\n";
        os << "            {\n";
        os << "              \"physicalLocation\": {\n";
        os << "                \"artifactLocation\": {\n";
        os << "                  \"uri\": \"" << EscapeJsonString(dep.from_target) << "/" << location_uri << "\"\n";
        os << "                },\n";
        os << "                \"region\": {\n";
        os << "                  \"startLine\": 1\n";
        os << "                }\n";
        os << "              }\n";
        os << "            }\n";
        os << "          ],\n";

        os << "          \"fingerprints\": {\n";
        os << "            \"primaryLocationLineHash\": \"" << ComputeSarifFingerprint("unused-dependency", dep.from_target + dep.to_target, dep.from_target) << "\"\n";
        os << "          },\n";

        os << "          \"properties\": {\n";
        os << "            \"fromTarget\": \"" << EscapeJsonString(dep.from_target) << "\",\n";
        os << "            \"toTarget\": \"" << EscapeJsonString(dep.to_target) << "\",\n";
        os << "            \"reason\": \"" << EscapeJsonString(dep.reason) << "\",\n";
        os << "            \"confidence\": \"" << ConfidenceLevelToString(dep.confidence) << "\"\n";
        os << "          }\n";

        os << "        }";
    }

    os << "\n      ],\n";  // results

    // ---- Invocation ----
    os << "      \"invocations\": [\n";
    os << "        {\n";
    os << "          \"executionSuccessful\": true,\n";
    os << "          \"startTimeUtc\": \"" << GetCurrentTimestampISO8601() << "\"\n";
    os << "        }\n";
    os << "      ]\n";

    os << "    }\n";   // run
    os << "  ]\n";     // runs
    os << "}\n";
}

std::string OutputReport::ComputeSarifFingerprint(
    const std::string& rule_id,
    const std::string& message,
    const std::string& location_uri) const {
    // Simple hash-based fingerprint using FNV-1a style combining
    // This provides stable deduplication across runs for the same issue.
    std::size_t hash = 2166136261u;
    auto fnv_step = [&hash](const std::string& str) {
        for (unsigned char c : str) {
            hash ^= static_cast<std::size_t>(c);
            hash *= 16777619u;
        }
    };
    fnv_step(rule_id);
    fnv_step(message);
    fnv_step(location_uri);

    std::ostringstream hex;
    hex << std::hex << std::setfill('0') << std::setw(16) << hash;
    return hex.str();
}

// ---------------------------------------------------------------------------
// Diff Report
// ---------------------------------------------------------------------------

namespace {

// Convert a cycle to a canonical string key for set-based comparison.
std::string CycleToKey(const CycleAnalysis& cycle) {
    if (cycle.cycle.empty()) {
        return "";
    }
    // Rotate to a canonical starting point: find the lexicographically
    // smallest element and rotate so it comes first.
    size_t min_idx = 0;
    for (size_t i = 1; i < cycle.cycle.size(); ++i) {
        if (cycle.cycle[i] < cycle.cycle[min_idx]) {
            min_idx = i;
        }
    }
    std::string key;
    for (size_t i = 0; i < cycle.cycle.size(); ++i) {
        if (i > 0) key += " -> ";
        key += cycle.cycle[(min_idx + i) % cycle.cycle.size()];
    }
    return key;
}

// Convert a removable dependency to a key for comparison.
std::string DepToKey(const RemovableDependency& dep) {
    return dep.from_target + " -> " + dep.to_target;
}

// Collect all removable dependency keys from a set of cycles.
std::unordered_set<std::string> CollectDepKeysFromCycles(
    const std::vector<CycleAnalysis>& cycles) {
    std::unordered_set<std::string> keys;
    for (const auto& cycle : cycles) {
        for (const auto& dep : cycle.removable_dependencies) {
            keys.insert(DepToKey(dep));
        }
    }
    return keys;
}

}  // namespace

std::string OutputReport::RenderDiffReport(
    const std::vector<CycleAnalysis>& old_cycles,
    const std::vector<CycleAnalysis>& new_cycles,
    const OutputFormat& format) const {

    // Build sets of canonical keys for comparison
    std::unordered_set<std::string> old_keys;
    for (const auto& c : old_cycles) {
        old_keys.insert(CycleToKey(c));
    }
    std::unordered_set<std::string> new_keys;
    for (const auto& c : new_cycles) {
        new_keys.insert(CycleToKey(c));
    }

    // Find new, resolved, and persistent cycles
    std::vector<CycleAnalysis> new_cycles_found;
    std::vector<CycleAnalysis> resolved_cycles;
    std::vector<CycleAnalysis> persistent_cycles;

    for (const auto& c : new_cycles) {
        std::string key = CycleToKey(c);
        if (old_keys.count(key) == 0) {
            new_cycles_found.push_back(c);
        } else {
            persistent_cycles.push_back(c);
        }
    }
    for (const auto& c : old_cycles) {
        std::string key = CycleToKey(c);
        if (new_keys.count(key) == 0) {
            resolved_cycles.push_back(c);
        }
    }

    // Collect removable deps from old and new cycles
    auto old_dep_keys = CollectDepKeysFromCycles(old_cycles);
    auto new_dep_keys = CollectDepKeysFromCycles(new_cycles);

    // Find new and fixed deps
    std::vector<RemovableDependency> new_deps;
    std::vector<RemovableDependency> fixed_deps;
    for (const auto& c : new_cycles) {
        for (const auto& dep : c.removable_dependencies) {
            std::string dk = DepToKey(dep);
            if (old_dep_keys.count(dk) == 0) {
                new_deps.push_back(dep);
            }
        }
    }
    for (const auto& c : old_cycles) {
        for (const auto& dep : c.removable_dependencies) {
            std::string dk = DepToKey(dep);
            if (new_dep_keys.count(dk) == 0) {
                fixed_deps.push_back(dep);
            }
        }
    }

    // Dispatch by format
    if (format == OutputFormat::JSON || format == OutputFormat::SARIF) {
        std::ostringstream os;
        os << "{\n";
        os << "  \"diff_report\": {\n";
        WriteJsonMetadata(os, "    ");
        os << "    \"timestamp\": \"" << EscapeJsonString(GetCurrentTimestamp()) << "\",\n";

        os << "    \"summary\": {\n";
        os << "      \"new_cycles\": " << new_cycles_found.size() << ",\n";
        os << "      \"resolved_cycles\": " << resolved_cycles.size() << ",\n";
        os << "      \"persistent_cycles\": " << persistent_cycles.size() << ",\n";
        os << "      \"new_unused_deps\": " << new_deps.size() << ",\n";
        os << "      \"fixed_deps\": " << fixed_deps.size() << "\n";
        os << "    },\n";

        // New cycles
        os << "    \"new_cycles\": [\n";
        for (size_t i = 0; i < new_cycles_found.size(); ++i) {
            const auto& c = new_cycles_found[i];
            os << "      { \"path\": \"" << EscapeJsonString(BuildCyclePath(c.cycle))
               << "\", \"type\": \"" << EscapeJsonString(CycleTypeToString(c.cycle_type)) << "\" }";
            if (i + 1 < new_cycles_found.size()) os << ",";
            os << "\n";
        }
        os << "    ],\n";

        // Resolved cycles
        os << "    \"resolved_cycles\": [\n";
        for (size_t i = 0; i < resolved_cycles.size(); ++i) {
            const auto& c = resolved_cycles[i];
            os << "      { \"path\": \"" << EscapeJsonString(BuildCyclePath(c.cycle))
               << "\", \"type\": \"" << EscapeJsonString(CycleTypeToString(c.cycle_type)) << "\" }";
            if (i + 1 < resolved_cycles.size()) os << ",";
            os << "\n";
        }
        os << "    ],\n";

        // New unused deps
        os << "    \"new_unused_deps\": [\n";
        for (size_t i = 0; i < new_deps.size(); ++i) {
            const auto& d = new_deps[i];
            os << "      { \"from\": \"" << EscapeJsonString(d.from_target)
               << "\", \"to\": \"" << EscapeJsonString(d.to_target)
               << "\", \"reason\": \"" << EscapeJsonString(d.reason) << "\" }";
            if (i + 1 < new_deps.size()) os << ",";
            os << "\n";
        }
        os << "    ],\n";

        // Fixed deps
        os << "    \"fixed_deps\": [\n";
        for (size_t i = 0; i < fixed_deps.size(); ++i) {
            const auto& d = fixed_deps[i];
            os << "      { \"from\": \"" << EscapeJsonString(d.from_target)
               << "\", \"to\": \"" << EscapeJsonString(d.to_target)
               << "\", \"reason\": \"" << EscapeJsonString(d.reason) << "\" }";
            if (i + 1 < fixed_deps.size()) os << ",";
            os << "\n";
        }
        os << "    ]\n";

        os << "  }\n";
        os << "}\n";
        return os.str();
    }

    if (format == OutputFormat::HTML) {
        std::ostringstream os;
        WriteHtmlDocumentStart(os, "Dependency Diff Report");
        WriteHtmlHeader(os, "Dependency Diff Report",
                        {{"Generated At", GetCurrentTimestamp()},
                         {"New Cycles", std::to_string(new_cycles_found.size())},
                         {"Resolved", std::to_string(resolved_cycles.size())}});

        // Summary dashboard
        os << "  <section class=\"panel\">\n";
        os << "    <div class=\"panel-header\">\n";
        os << "      <h2>Summary</h2>\n";
        os << "      <p>Comparison of two analysis runs showing what changed.</p>\n";
        os << "    </div>\n";
        os << "    <div class=\"metric-grid\">\n";
        WriteHtmlMetricCard(os, "New Cycles", std::to_string(new_cycles_found.size()), "danger");
        WriteHtmlMetricCard(os, "Resolved Cycles", std::to_string(resolved_cycles.size()), "success");
        WriteHtmlMetricCard(os, "Persistent Cycles", std::to_string(persistent_cycles.size()), "warning");
        WriteHtmlMetricCard(os, "New Unused Deps", std::to_string(new_deps.size()), "danger");
        WriteHtmlMetricCard(os, "Fixed Deps", std::to_string(fixed_deps.size()), "success");
        os << "    </div>\n";
        os << "  </section>\n";

        // New cycles
        if (!new_cycles_found.empty()) {
            os << "  <section class=\"panel\">\n";
            os << "    <div class=\"panel-header\">\n";
            os << "      <h2>New Cycles</h2>\n";
            os << "      <p>Cycles that appeared in the latest run.</p>\n";
            os << "    </div>\n";
            os << "    <div class=\"stack-list\">\n";
            for (const auto& c : new_cycles_found) {
                os << "      <article class=\"item-card tone-danger\">\n";
                os << "        <div class=\"item-main\">\n";
                os << "          <h3>" << EscapeHtmlString(CycleTypeToString(c.cycle_type)) << "</h3>\n";
                os << "          <p class=\"path-block\">" << EscapeHtmlString(BuildCyclePath(c.cycle)) << "</p>\n";
                os << "        </div>\n";
                os << "        <div class=\"item-side\"><span class=\"chip chip-danger\">NEW</span></div>\n";
                os << "      </article>\n";
            }
            os << "    </div>\n";
            os << "  </section>\n";
        }

        // Resolved cycles
        if (!resolved_cycles.empty()) {
            os << "  <section class=\"panel\">\n";
            os << "    <div class=\"panel-header\">\n";
            os << "      <h2>Resolved Cycles</h2>\n";
            os << "      <p>Cycles that were present before but are now gone.</p>\n";
            os << "    </div>\n";
            os << "    <div class=\"stack-list\">\n";
            for (const auto& c : resolved_cycles) {
                os << "      <article class=\"item-card tone-success\">\n";
                os << "        <div class=\"item-main\">\n";
                os << "          <h3>" << EscapeHtmlString(CycleTypeToString(c.cycle_type)) << "</h3>\n";
                os << "          <p class=\"path-block\">" << EscapeHtmlString(BuildCyclePath(c.cycle)) << "</p>\n";
                os << "        </div>\n";
                os << "        <div class=\"item-side\"><span class=\"chip chip-success\">RESOLVED</span></div>\n";
                os << "      </article>\n";
            }
            os << "    </div>\n";
            os << "  </section>\n";
        }

        // Fixed deps
        if (!fixed_deps.empty()) {
            os << "  <section class=\"panel\">\n";
            os << "    <div class=\"panel-header\">\n";
            os << "      <h2>Fixed Dependencies</h2>\n";
            os << "      <p>Previously unused dependencies that are no longer flagged.</p>\n";
            os << "    </div>\n";
            os << "    <div class=\"stack-list\">\n";
            for (const auto& d : fixed_deps) {
                os << "      <article class=\"item-card tone-success\">\n";
                os << "        <div class=\"item-main\">\n";
                os << "          <h3>" << EscapeHtmlString(d.from_target) << " &rarr; " << EscapeHtmlString(d.to_target) << "</h3>\n";
                os << "          <p>" << EscapeHtmlString(d.reason) << "</p>\n";
                os << "        </div>\n";
                os << "        <div class=\"item-side\"><span class=\"chip chip-success\">FIXED</span></div>\n";
                os << "      </article>\n";
            }
            os << "    </div>\n";
            os << "  </section>\n";
        }

        WriteHtmlDocumentEnd(os);
        return os.str();
    }

    // Default: Console / Markdown
    std::ostringstream os;

    if (format == OutputFormat::MARKDOWN) {
        os << "# Dependency Diff Report\n\n";
        os << "- **Generated At**: " << GetCurrentTimestamp() << "\n\n";
        os << "| Metric              | Count |\n";
        os << "|---------------------|-------|\n";
        os << "| New Cycles          | " << new_cycles_found.size() << " |\n";
        os << "| Resolved Cycles     | " << resolved_cycles.size() << " |\n";
        os << "| Persistent Cycles   | " << persistent_cycles.size() << " |\n";
        os << "| New Unused Deps     | " << new_deps.size() << " |\n";
        os << "| Fixed Deps          | " << fixed_deps.size() << " |\n\n";

        if (!new_cycles_found.empty()) {
            os << "## New Cycles\n\n";
            for (const auto& c : new_cycles_found) {
                os << "- **" << CycleTypeToString(c.cycle_type) << "**: `"
                   << BuildCyclePath(c.cycle) << "`\n";
            }
            os << "\n";
        }
        if (!resolved_cycles.empty()) {
            os << "## Resolved Cycles\n\n";
            for (const auto& c : resolved_cycles) {
                os << "- **" << CycleTypeToString(c.cycle_type) << "**: `"
                   << BuildCyclePath(c.cycle) << "`\n";
            }
            os << "\n";
        }
        if (!new_deps.empty()) {
            os << "## New Unused Dependencies\n\n";
            os << "| From Target | To Target | Reason |\n";
            os << "|-------------|-----------|--------|\n";
            for (const auto& d : new_deps) {
                os << "| " << d.from_target << " | " << d.to_target
                   << " | " << d.reason << " |\n";
            }
            os << "\n";
        }
        if (!fixed_deps.empty()) {
            os << "## Fixed Dependencies\n\n";
            os << "| From Target | To Target | Reason |\n";
            os << "|-------------|-----------|--------|\n";
            for (const auto& d : fixed_deps) {
                os << "| " << d.from_target << " | " << d.to_target
                   << " | " << d.reason << " |\n";
            }
            os << "\n";
        }
    } else {
        // Console format
        os << "========================================\n";
        os << "   Dependency Diff Report\n";
        os << "   Generated: " << GetCurrentTimestamp() << "\n";
        os << "========================================\n\n";

        os << "Summary:\n";
        os << "  New Cycles:        " << new_cycles_found.size() << "\n";
        os << "  Resolved Cycles:   " << resolved_cycles.size() << "\n";
        os << "  Persistent Cycles: " << persistent_cycles.size() << "\n";
        os << "  New Unused Deps:   " << new_deps.size() << "\n";
        os << "  Fixed Deps:        " << fixed_deps.size() << "\n\n";

        if (!new_cycles_found.empty()) {
            os << "New Cycles:\n";
            for (const auto& c : new_cycles_found) {
                os << "  + [" << CycleTypeToString(c.cycle_type) << "] "
                   << BuildCyclePath(c.cycle) << "\n";
            }
            os << "\n";
        }
        if (!resolved_cycles.empty()) {
            os << "Resolved Cycles:\n";
            for (const auto& c : resolved_cycles) {
                os << "  - [" << CycleTypeToString(c.cycle_type) << "] "
                   << BuildCyclePath(c.cycle) << "\n";
            }
            os << "\n";
        }
        if (!fixed_deps.empty()) {
            os << "Fixed Dependencies:\n";
            for (const auto& d : fixed_deps) {
                os << "  - " << d.from_target << " -> " << d.to_target;
                if (!d.reason.empty()) os << " (" << d.reason << ")";
                os << "\n";
            }
            os << "\n";
        }

        os << "========================================\n";
    }

    return os.str();
}

// ---------------------------------------------------------------------------
// HTML Helpers: Table of Contents & Severity Dashboard
// ---------------------------------------------------------------------------

void OutputReport::WriteHtmlTableOfContents(
    std::ostream& os,
    const std::vector<std::pair<std::string, std::string>>& entries) const {
    os << "  <nav class=\"toc\">\n";
    os << "    <h3>Table of Contents</h3>\n";
    os << "    <ul>\n";
    for (const auto& [anchor, label] : entries) {
        os << "      <li><a href=\"#" << EscapeHtmlString(anchor)
           << "\">" << EscapeHtmlString(label) << "</a></li>\n";
    }
    os << "    </ul>\n";
    os << "  </nav>\n";
}

void OutputReport::WriteHtmlSeverityDashboard(
    std::ostream& os,
    int critical_count,
    int high_count,
    int medium_count,
    int low_count,
    int info_count) const {
    os << "  <div class=\"severity-dashboard\">\n";

    os << "    <div class=\"severity-card sev-critical\">\n";
    os << "      <div class=\"count\">" << critical_count << "</div>\n";
    os << "      <div class=\"sev-label\">Critical</div>\n";
    os << "    </div>\n";

    os << "    <div class=\"severity-card sev-high\">\n";
    os << "      <div class=\"count\">" << high_count << "</div>\n";
    os << "      <div class=\"sev-label\">High</div>\n";
    os << "    </div>\n";

    os << "    <div class=\"severity-card sev-medium\">\n";
    os << "      <div class=\"count\">" << medium_count << "</div>\n";
    os << "      <div class=\"sev-label\">Medium</div>\n";
    os << "    </div>\n";

    os << "    <div class=\"severity-card sev-low\">\n";
    os << "      <div class=\"count\">" << low_count << "</div>\n";
    os << "      <div class=\"sev-label\">Low</div>\n";
    os << "    </div>\n";

    os << "    <div class=\"severity-card sev-info\">\n";
    os << "      <div class=\"count\">" << info_count << "</div>\n";
    os << "      <div class=\"sev-label\">Info</div>\n";
    os << "    </div>\n";

    os << "  </div>\n";
}
