#include <gtest/gtest.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "output/OutputReport.h"
#include "analysis/CycleDetector.h"
#include "struct.h"

// ---------------------------------------------------------------------------
// Test 1: RenderCycleReport with empty cycles -> valid JSON output
// ---------------------------------------------------------------------------
TEST(OutputReportTest, RenderCycleReportEmptyCyclesJson) {
    OutputReport report;
    std::vector<CycleAnalysis> empty;

    std::string json = report.RenderCycleReport(empty, OutputFormat::JSON);

    // Should be valid JSON with total_cycles = 0
    EXPECT_NE(json.find("\"total_cycles\": 0"), std::string::npos);
    EXPECT_NE(json.find('{'), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 2: RenderCycleReport with empty cycles -> valid Markdown output
// ---------------------------------------------------------------------------
TEST(OutputReportTest, RenderCycleReportEmptyCyclesMarkdown) {
    OutputReport report;
    std::vector<CycleAnalysis> empty;

    std::string md = report.RenderCycleReport(empty, OutputFormat::MARKDOWN);

    EXPECT_NE(md.find("0"), std::string::npos);  // should mention zero cycles
}

// ---------------------------------------------------------------------------
// Test 3: RenderCycleReport with one cycle -> JSON contains cycle path
// ---------------------------------------------------------------------------
TEST(OutputReportTest, RenderCycleReportOneCycleJson) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"//pkg:A", "//pkg:B"};
    analysis.cycle_type = CycleType::DIRECT_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    std::string json = report.RenderCycleReport({analysis}, OutputFormat::JSON);

    // Must contain the two cycle nodes
    EXPECT_NE(json.find("//pkg:A"), std::string::npos);
    EXPECT_NE(json.find("//pkg:B"), std::string::npos);
    EXPECT_NE(json.find("\"total_cycles\": 1"), std::string::npos);
    EXPECT_NE(json.find("DIRECT_CYCLE"), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 4: RenderUnusedDependenciesReport with empty list -> valid output
// ---------------------------------------------------------------------------
TEST(OutputReportTest, RenderUnusedDepsEmptyListJson) {
    OutputReport report;
    std::vector<RemovableDependency> empty;

    std::string json = report.RenderUnusedDependenciesReport(empty, OutputFormat::JSON);

    EXPECT_NE(json.find("\"total_unused_dependencies\": 0"), std::string::npos);
    EXPECT_NE(json.find('{'), std::string::npos);
}

TEST(OutputReportTest, RenderUnusedDepsEmptyListMarkdown) {
    OutputReport report;
    std::vector<RemovableDependency> empty;

    std::string md = report.RenderUnusedDependenciesReport(empty, OutputFormat::MARKDOWN);
    EXPECT_FALSE(md.empty());
}

// ---------------------------------------------------------------------------
// Test 5: RenderUnusedDependenciesReport with multiple deps -> all deps present
// ---------------------------------------------------------------------------
TEST(OutputReportTest, RenderUnusedDepsMultipleDepsJson) {
    OutputReport report;

    RemovableDependency dep1;
    dep1.from_target = "//pkg:A";
    dep1.to_target   = "//pkg:B";
    dep1.reason      = "No headers used";
    dep1.confidence  = ConfidenceLevel::HIGH;

    RemovableDependency dep2;
    dep2.from_target = "//pkg:C";
    dep2.to_target   = "//pkg:D";
    dep2.reason      = "Transitive dep not needed";
    dep2.confidence  = ConfidenceLevel::MEDIUM;

    std::string json = report.RenderUnusedDependenciesReport({dep1, dep2}, OutputFormat::JSON);

    EXPECT_NE(json.find("//pkg:A"), std::string::npos);
    EXPECT_NE(json.find("//pkg:B"), std::string::npos);
    EXPECT_NE(json.find("//pkg:C"), std::string::npos);
    EXPECT_NE(json.find("//pkg:D"), std::string::npos);
    EXPECT_NE(json.find("No headers used"), std::string::npos);
    EXPECT_NE(json.find("Transitive dep not needed"), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 6: JSON output contains expected top-level keys
// ---------------------------------------------------------------------------
TEST(OutputReportTest, JsonOutputContainsExpectedKeys) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"//pkg:X", "//pkg:Y", "//pkg:Z"};
    analysis.cycle_type = CycleType::SIMPLE_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    std::string json = report.RenderCycleReport({analysis}, OutputFormat::JSON);

    // Top-level keys expected in cycle JSON report
    EXPECT_NE(json.find("\"report\""), std::string::npos);
    EXPECT_NE(json.find("\"total_cycles\""), std::string::npos);
    EXPECT_NE(json.find("\"cycles\""), std::string::npos);
    EXPECT_NE(json.find("\"type\""), std::string::npos);
    EXPECT_NE(json.find("\"length\""), std::string::npos);
    EXPECT_NE(json.find("\"path\""), std::string::npos);
    EXPECT_NE(json.find("\"timestamp\""), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 7: EscapeJsonString handles quotes and backslashes
//     We test this indirectly: feed special chars into the report and verify
//     the output does not contain raw unescaped versions that would break JSON.
// ---------------------------------------------------------------------------
TEST(OutputReportTest, SpecialCharactersEscapedInJson) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"target_with\"quote", "target_with\\backslash"};
    analysis.cycle_type = CycleType::SIMPLE_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    std::string json = report.RenderCycleReport({analysis}, OutputFormat::JSON);

    // The raw quote inside the target name must be escaped as \"
    // There should be no occurrence of a quote NOT preceded by a backslash
    // in the middle of the target name.  The simplest check: the escaped
    // forms \"  and \\  should appear.
    EXPECT_NE(json.find("\\\""), std::string::npos);   // escaped quote
    EXPECT_NE(json.find("\\\\"), std::string::npos);   // escaped backslash
}

// ---------------------------------------------------------------------------
// Test 8: Console format produces non-empty output
// ---------------------------------------------------------------------------
TEST(OutputReportTest, ConsoleFormatNonEmpty) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"//app:main", "//app:util"};
    analysis.cycle_type = CycleType::DIRECT_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    std::string out = report.RenderCycleReport({analysis}, OutputFormat::CONSOLE);
    EXPECT_FALSE(out.empty());
    EXPECT_NE(out.find("//app:main"), std::string::npos);
    EXPECT_NE(out.find("//app:util"), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 9: HTML format produces basic structure
// ---------------------------------------------------------------------------
TEST(OutputReportTest, HtmlFormatContainsHtmlTags) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"//pkg:A", "//pkg:B"};
    analysis.cycle_type = CycleType::DIRECT_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    std::string html = report.RenderCycleReport({analysis}, OutputFormat::HTML);
    EXPECT_NE(html.find("<html"), std::string::npos);
    EXPECT_NE(html.find("</html>"), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 10: SetOutputPath and SetIncludeSuggestions do not crash
// ---------------------------------------------------------------------------
TEST(OutputReportTest, SettersDoNotCrash) {
    OutputReport report;
    report.SetOutputPath("/tmp/test_report.json");
    report.SetIncludeSuggestions(false);
    report.SetIncludeSuggestions(true);

    // Render a simple report to ensure the object is usable after setting.
    std::vector<CycleAnalysis> empty;
    std::string json = report.RenderCycleReport(empty, OutputFormat::JSON);
    EXPECT_FALSE(json.empty());
}

// ---------------------------------------------------------------------------
// Test 11: HTML overview reports the longest cycle length
// ---------------------------------------------------------------------------
TEST(OutputReportTest, HtmlShowsLongestCycleLength) {
    OutputReport report;

    CycleAnalysis short_cycle;
    short_cycle.cycle = {"//pkg:A", "//pkg:B"};
    short_cycle.cycle_type = CycleType::DIRECT_CYCLE;
    short_cycle.contains_test_targets = false;
    short_cycle.contains_external_deps = false;

    CycleAnalysis long_cycle;
    long_cycle.cycle = {"//pkg:A", "//pkg:B", "//pkg:C", "//pkg:D"};
    long_cycle.cycle_type = CycleType::COMPLEX_CYCLE;
    long_cycle.contains_test_targets = false;
    long_cycle.contains_external_deps = false;

    const std::string html = report.RenderCycleReport({short_cycle, long_cycle}, OutputFormat::HTML);
    EXPECT_NE(html.find("<div class=\"label\">最长循环</div>\n        <div class=\"value\">4</div>"),
              std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 12: JSON escapes control characters as \uXXXX
// ---------------------------------------------------------------------------
TEST(OutputReportTest, EscapesControlCharactersInJson) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {std::string("//pkg:bad\x01name")};
    analysis.cycle_type = CycleType::SIMPLE_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    const std::string json = report.RenderCycleReport({analysis}, OutputFormat::JSON);
    EXPECT_NE(json.find("\\u0001"), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 13: Build-time report rejects unsupported formats
// ---------------------------------------------------------------------------
TEST(OutputReportTest, BuildTimeRejectsUnsupportedFormats) {
    OutputReport report;
    bazel_analyzer::AnalysisResult result;

    EXPECT_THROW(report.RenderBuildTimeReport(result, OutputFormat::CSV), std::invalid_argument);
    EXPECT_THROW(report.RenderBuildTimeReport(result, OutputFormat::DOT), std::invalid_argument);
    EXPECT_THROW(report.RenderBuildTimeReport(result, OutputFormat::SARIF), std::invalid_argument);
}

// ---------------------------------------------------------------------------
// Test 15: Rendering to a non-stdout stream never emits ANSI escapes
// ---------------------------------------------------------------------------
TEST(OutputReportTest, StreamOutputHasNoAnsiEscapes) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"//pkg:A", "//pkg:B"};
    analysis.cycle_type = CycleType::DIRECT_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    const std::string cycle_out = report.RenderCycleReport({analysis}, OutputFormat::CONSOLE);
    EXPECT_EQ(cycle_out.find('\033'), std::string::npos);

    std::vector<RemovableDependency> deps;
    const std::string deps_out = report.RenderUnusedDependenciesReport(deps, OutputFormat::CONSOLE);
    EXPECT_EQ(deps_out.find('\033'), std::string::npos);
}

// ---------------------------------------------------------------------------
// Test 16: Cycle reports reject CSV instead of silently falling back
// ---------------------------------------------------------------------------
TEST(OutputReportTest, CycleRejectsCsvFormat) {
    OutputReport report;

    CycleAnalysis analysis;
    analysis.cycle = {"//pkg:A", "//pkg:B"};
    analysis.cycle_type = CycleType::DIRECT_CYCLE;
    analysis.contains_test_targets = false;
    analysis.contains_external_deps = false;

    EXPECT_THROW(report.RenderCycleReport({analysis}, OutputFormat::CSV), std::invalid_argument);
    EXPECT_THROW(report.GenerateCycleReport({analysis}, OutputFormat::CSV), std::invalid_argument);

    // DOT and SARIF remain supported for cycle reports.
    EXPECT_NO_THROW(report.RenderCycleReport({analysis}, OutputFormat::DOT));
    EXPECT_NO_THROW(report.RenderCycleReport({analysis}, OutputFormat::SARIF));
}
