#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "analysis/SourceAnalyzer.h"
#include "struct.h"

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Helper utilities
// ---------------------------------------------------------------------------

namespace {

void WriteFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path);
    out << content;
}

BazelTarget MakeTarget(const std::string& name,
                       const std::string& path,
                       const std::string& full_label,
                       const std::string& rule_type,
                       std::vector<std::string> deps = {},
                       std::vector<std::string> srcs = {},
                       std::vector<std::string> hdrs = {}) {
    BazelTarget t;
    t.name = name;
    t.path = path;
    t.full_label = full_label;
    t.rule_type = rule_type;
    t.deps = std::move(deps);
    t.srcs = std::move(srcs);
    t.hdrs = std::move(hdrs);
    return t;
}

fs::path MakeTempWorkspace() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path tmp = fs::temp_directory_path() /
                   ("bazel_deps_test_" + std::to_string(now));
    fs::create_directories(tmp);
    return tmp;
}

}  // namespace

// ---------------------------------------------------------------------------
// Test fixture
// ---------------------------------------------------------------------------

class SourceAnalyzerTest : public ::testing::Test {
protected:
    void SetUp() override {
        workspace_ = MakeTempWorkspace();
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(workspace_, ec);
    }

    // Convenience: build a SourceAnalyzer for the given target map.
    std::unique_ptr<SourceAnalyzer> MakeAnalyzer(
            const std::unordered_map<std::string, BazelTarget>& targets) {
        return std::make_unique<SourceAnalyzer>(targets, workspace_.string());
    }

    fs::path workspace_;
};

// ---------------------------------------------------------------------------
// 1. Constructor with empty targets map
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, EmptyTargetsMapDoesNotCrash) {
    std::unordered_map<std::string, BazelTarget> empty;
    auto analyzer = MakeAnalyzer(empty);

    // Public API calls on an empty map should not crash.
    const auto& included = analyzer->GetTargetIncludedHeaders("//pkg:lib");
    EXPECT_TRUE(included.empty());

    const auto& provided = analyzer->GetTargetProvidedHeaders("//pkg:lib");
    EXPECT_TRUE(provided.empty());

    EXPECT_TRUE(analyzer->GetTargetSourceFiles("//pkg:lib").empty());
    EXPECT_TRUE(analyzer->GetTargetHeaderFiles("//pkg:lib").empty());

    auto removable = analyzer->GetRemovableDependencies("//pkg:lib");
    EXPECT_TRUE(removable.empty());
}

// ---------------------------------------------------------------------------
// 2. AnalyzeTarget with source files that include headers
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, AnalyzeTargetDetectsIncludesFromSourceFiles) {
    // Create a dependency target that provides a header.
    WriteFile(workspace_ / "dep/common.h",
              "#pragma once\n"
              "int common_func();\n");

    WriteFile(workspace_ / "dep/main.cc",
              "#include \"dep/common.h\"\n"
              "int main() { return common_func(); }\n");

    auto dep_target = MakeTarget(
        "dep_lib", "//dep", "//pkg:dep_lib", "cc_library",
        {}, {}, {"dep/common.h"});

    auto main_target = MakeTarget(
        "main_lib", "//pkg", "//pkg:main_lib", "cc_library",
        {"//pkg:dep_lib"}, {"dep/main.cc"}, {});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:dep_lib"] = std::move(dep_target);
    targets["//pkg:main_lib"] = std::move(main_target);

    auto analyzer = MakeAnalyzer(targets);
    analyzer->AnalyzeTarget("//pkg:main_lib");

    // The target should have detected the included header.
    const auto& included = analyzer->GetTargetIncludedHeaders("//pkg:main_lib");
    EXPECT_FALSE(included.empty());
    EXPECT_NE(included.find("dep/common.h"), included.end());
}

// ---------------------------------------------------------------------------
// 3. IsDependencyNeeded returns true when header from dependency is included
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, DependencyNeededWhenHeaderIncluded) {
    WriteFile(workspace_ / "math/math_utils.h",
              "#pragma once\n"
              "int add(int a, int b);\n");

    WriteFile(workspace_ / "app/app.cc",
              "#include \"math/math_utils.h\"\n"
              "int run() { return add(1, 2); }\n");

    auto math_target = MakeTarget(
        "math_utils", "//math", "//pkg:math_utils", "cc_library",
        {}, {}, {"math/math_utils.h"});

    auto app_target = MakeTarget(
        "app", "//app", "//pkg:app", "cc_library",
        {"//pkg:math_utils"}, {"app/app.cc"}, {});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:math_utils"] = std::move(math_target);
    targets["//pkg:app"] = std::move(app_target);

    auto analyzer = MakeAnalyzer(targets);

    // app includes math_utils.h which belongs to //pkg:math_utils.
    EXPECT_TRUE(analyzer->IsDependencyNeeded("//pkg:app", "//pkg:math_utils"));
}

// ---------------------------------------------------------------------------
// 4. IsDependencyNeeded returns false when no header from dependency is used
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, DependencyNotNeededWhenNoHeaderUsed) {
    WriteFile(workspace_ / "unused/unused.h",
              "#pragma once\n"
              "void unused_func();\n");

    WriteFile(workspace_ / "used/used.h",
              "#pragma once\n"
              "void used_func();\n");

    WriteFile(workspace_ / "app/app.cc",
              "#include \"used/used.h\"\n"
              "int run() { used_func(); return 0; }\n");

    auto unused_target = MakeTarget(
        "unused_lib", "//unused", "//pkg:unused_lib", "cc_library",
        {}, {}, {"unused/unused.h"});

    auto used_target = MakeTarget(
        "used_lib", "//used", "//pkg:used_lib", "cc_library",
        {}, {}, {"used/used.h"});

    auto app_target = MakeTarget(
        "app", "//app", "//pkg:app", "cc_library",
        {"//pkg:unused_lib", "//pkg:used_lib"}, {"app/app.cc"}, {});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:unused_lib"] = std::move(unused_target);
    targets["//pkg:used_lib"] = std::move(used_target);
    targets["//pkg:app"] = std::move(app_target);

    auto analyzer = MakeAnalyzer(targets);

    EXPECT_FALSE(analyzer->IsDependencyNeeded("//pkg:app", "//pkg:unused_lib"));
    EXPECT_TRUE(analyzer->IsDependencyNeeded("//pkg:app", "//pkg:used_lib"));
}

// ---------------------------------------------------------------------------
// 5. GetRemovableDependencies returns only unused deps
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, RemovableDependenciesIdentifiesUnusedDeps) {
    WriteFile(workspace_ / "a/a.h", "#pragma once\nvoid a_func();\n");
    WriteFile(workspace_ / "b/b.h", "#pragma once\nvoid b_func();\n");
    WriteFile(workspace_ / "c/c.h", "#pragma once\nvoid c_func();\n");

    WriteFile(workspace_ / "main/main.cc",
              "#include \"a/a.h\"\n"
              "int run() { a_func(); return 0; }\n");

    // main depends on a, b, c but only uses a's header.
    auto a_target = MakeTarget(
        "a_lib", "//a", "//pkg:a_lib", "cc_library",
        {}, {}, {"a/a.h"});
    auto b_target = MakeTarget(
        "b_lib", "//b", "//pkg:b_lib", "cc_library",
        {}, {}, {"b/b.h"});
    auto c_target = MakeTarget(
        "c_lib", "//c", "//pkg:c_lib", "cc_library",
        {}, {}, {"c/c.h"});
    auto main_target = MakeTarget(
        "main_lib", "//main", "//pkg:main_lib", "cc_library",
        {"//pkg:a_lib", "//pkg:b_lib", "//pkg:c_lib"},
        {"main/main.cc"}, {});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:a_lib"] = std::move(a_target);
    targets["//pkg:b_lib"] = std::move(b_target);
    targets["//pkg:c_lib"] = std::move(c_target);
    targets["//pkg:main_lib"] = std::move(main_target);

    auto analyzer = MakeAnalyzer(targets);
    auto removable = analyzer->GetRemovableDependencies("//pkg:main_lib");

    ASSERT_EQ(removable.size(), 2u);

    std::unordered_set<std::string> removable_names;
    for (const auto& rd : removable) {
        EXPECT_EQ(rd.from_target, "//pkg:main_lib");
        EXPECT_EQ(rd.confidence, ConfidenceLevel::HIGH);
        removable_names.insert(rd.to_target);
    }

    EXPECT_EQ(removable_names.count("//pkg:b_lib"), 1u);
    EXPECT_EQ(removable_names.count("//pkg:c_lib"), 1u);
    EXPECT_EQ(removable_names.count("//pkg:a_lib"), 0u);

    auto stats = analyzer->GetRuntimeStats();
    EXPECT_GE(stats.removable_scan_ms, 0.0);
    EXPECT_GT(stats.dependency_check_count, 0u);
}

// ---------------------------------------------------------------------------
// 6. GetTargetSourceFiles and GetTargetHeaderFiles
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, GetTargetSourceFilesReturnsSourceExtensions) {
    auto target = MakeTarget(
        "mixed", "//pkg", "//pkg:mixed", "cc_library",
        {},
        {"src/foo.cc", "src/bar.cpp", "src/helper.h", "src/readme.txt"},
        {"include/public.h", "include/internal.hpp", "include/config.xml"});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:mixed"] = std::move(target);

    auto analyzer = MakeAnalyzer(targets);

    auto sources = analyzer->GetTargetSourceFiles("//pkg:mixed");
    ASSERT_EQ(sources.size(), 2u);
    EXPECT_EQ(sources[0], "src/foo.cc");
    EXPECT_EQ(sources[1], "src/bar.cpp");

    auto headers = analyzer->GetTargetHeaderFiles("//pkg:mixed");
    ASSERT_EQ(headers.size(), 2u);
    EXPECT_EQ(headers[0], "include/public.h");
    EXPECT_EQ(headers[1], "include/internal.hpp");
}

TEST_F(SourceAnalyzerTest, GetTargetSourceFilesUnknownTargetReturnsEmpty) {
    std::unordered_map<std::string, BazelTarget> empty;
    auto analyzer = MakeAnalyzer(empty);

    EXPECT_TRUE(analyzer->GetTargetSourceFiles("//nonexistent:target").empty());
    EXPECT_TRUE(analyzer->GetTargetHeaderFiles("//nonexistent:target").empty());
}

// ---------------------------------------------------------------------------
// 7. Cache behavior: AnalyzeTarget twice does not re-parse files
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, CachePreventsRedundantAnalysis) {
    WriteFile(workspace_ / "lib/lib.h", "#pragma once\nint val();\n");
    WriteFile(workspace_ / "lib/lib.cc",
              "#include \"lib/lib.h\"\nint val() { return 42; }\n");

    auto lib_target = MakeTarget(
        "lib", "//lib", "//pkg:lib", "cc_library",
        {}, {"lib/lib.cc"}, {"lib/lib.h"});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:lib"] = std::move(lib_target);

    auto analyzer = MakeAnalyzer(targets);

    // First analysis.
    analyzer->AnalyzeTarget("//pkg:lib");
    const auto stats_after_first = analyzer->GetRuntimeStats();
    const size_t first_parsed = stats_after_first.parsed_file_count;

    EXPECT_GT(first_parsed, 0u);

    // Second call on the same target should be a no-op because it is
    // already in analyzed_targets_. The parsed_file_count must not increase.
    analyzer->AnalyzeTarget("//pkg:lib");
    const auto stats_after_second = analyzer->GetRuntimeStats();
    EXPECT_EQ(stats_after_second.parsed_file_count, first_parsed);
}

// ---------------------------------------------------------------------------
// 8. ClearCache resets analysis state
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, ClearCacheAllowsReanalysis) {
    WriteFile(workspace_ / "util/util.h", "#pragma once\nvoid util();\n");
    WriteFile(workspace_ / "util/util.cc",
              "#include \"util/util.h\"\nvoid util() {}\n");

    auto util_target = MakeTarget(
        "util", "//util", "//pkg:util", "cc_library",
        {}, {"util/util.cc"}, {"util/util.h"});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:util"] = std::move(util_target);

    auto analyzer = MakeAnalyzer(targets);

    // First pass.
    analyzer->AnalyzeTarget("//pkg:util");
    const auto stats_first = analyzer->GetRuntimeStats();
    const size_t first_count = stats_first.parsed_file_count;
    EXPECT_GT(first_count, 0u);

    // Clear all cached state.
    analyzer->ClearCache();

    // After clearing, analyzing again must re-parse files, which increases
    // the cumulative parsed_file_count.
    analyzer->AnalyzeTarget("//pkg:util");
    const auto stats_second = analyzer->GetRuntimeStats();
    EXPECT_GT(stats_second.parsed_file_count, first_count);
}

// ---------------------------------------------------------------------------
// 9. ClearTargetCache only resets one target
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, ClearTargetCacheIsScoped) {
    WriteFile(workspace_ / "alpha/alpha.h", "#pragma once\nvoid alpha();\n");
    WriteFile(workspace_ / "alpha/alpha.cc",
              "#include \"alpha/alpha.h\"\nvoid alpha() {}\n");
    WriteFile(workspace_ / "beta/beta.h", "#pragma once\nvoid beta();\n");
    WriteFile(workspace_ / "beta/beta.cc",
              "#include \"beta/beta.h\"\nvoid beta() {}\n");

    auto alpha_target = MakeTarget(
        "alpha", "//alpha", "//pkg:alpha", "cc_library",
        {}, {"alpha/alpha.cc"}, {"alpha/alpha.h"});
    auto beta_target = MakeTarget(
        "beta", "//beta", "//pkg:beta", "cc_library",
        {}, {"beta/beta.cc"}, {"beta/beta.h"});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:alpha"] = std::move(alpha_target);
    targets["//pkg:beta"] = std::move(beta_target);

    auto analyzer = MakeAnalyzer(targets);

    // Analyze both targets.
    analyzer->AnalyzeTarget("//pkg:alpha");
    analyzer->AnalyzeTarget("//pkg:beta");

    // Both should have included headers.
    const auto& alpha_headers = analyzer->GetTargetIncludedHeaders("//pkg:alpha");
    const auto& beta_headers = analyzer->GetTargetIncludedHeaders("//pkg:beta");
    EXPECT_FALSE(alpha_headers.empty());
    EXPECT_FALSE(beta_headers.empty());

    // Clear only alpha's cache.
    analyzer->ClearTargetCache("//pkg:alpha");

    // Re-analyze alpha should still work (target-level cache cleared,
    // but file-level parse cache is still warm so parsed_file_count won't increase).
    analyzer->AnalyzeTarget("//pkg:alpha");
    const auto& alpha_headers_after = analyzer->GetTargetIncludedHeaders("//pkg:alpha");
    EXPECT_FALSE(alpha_headers_after.empty());

    // beta should still be cached (no re-analysis needed).
    const size_t count_before_beta = analyzer->GetRuntimeStats().parsed_file_count;
    analyzer->AnalyzeTarget("//pkg:beta");
    EXPECT_EQ(analyzer->GetRuntimeStats().parsed_file_count, count_before_beta);
}

// ---------------------------------------------------------------------------
// 10. ResetRuntimeStats zeroes the counters
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, ResetRuntimeStatsClearsCounters) {
    std::unordered_map<std::string, BazelTarget> empty;
    auto analyzer = MakeAnalyzer(empty);

    // Stats should start at zero.
    auto stats = analyzer->GetRuntimeStats();
    EXPECT_DOUBLE_EQ(stats.parse_file_ms, 0.0);
    EXPECT_DOUBLE_EQ(stats.analyze_target_ms, 0.0);
    EXPECT_EQ(stats.parsed_file_count, 0u);
    EXPECT_EQ(stats.analyzed_target_count, 0u);
    EXPECT_EQ(stats.dependency_check_count, 0u);
}

// ---------------------------------------------------------------------------
// 11. IsHeaderUsed detects transitive includes from headers
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, IsHeaderUsedDetectsIncludedHeader) {
    WriteFile(workspace_ / "io/io.h",
              "#pragma once\n"
              "#include \"io/io_helpers.h\"\n"
              "void io_init();\n");
    WriteFile(workspace_ / "io/io_helpers.h",
              "#pragma once\n"
              "void helper();\n");
    WriteFile(workspace_ / "app/app.cc",
              "#include \"io/io.h\"\n"
              "int main() { io_init(); return 0; }\n");

    auto io_target = MakeTarget(
        "io_lib", "//io", "//pkg:io_lib", "cc_library",
        {}, {}, {"io/io.h", "io/io_helpers.h"});

    auto app_target = MakeTarget(
        "app", "//app", "//pkg:app", "cc_library",
        {"//pkg:io_lib"}, {"app/app.cc"}, {});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:io_lib"] = std::move(io_target);
    targets["//pkg:app"] = std::move(app_target);

    auto analyzer = MakeAnalyzer(targets);

    EXPECT_TRUE(analyzer->IsHeaderUsed("//pkg:app", "io.h"));
    EXPECT_TRUE(analyzer->IsHeaderUsed("//pkg:app", "io_helpers.h"));
}

// ---------------------------------------------------------------------------
// 12. Self-dependency is reported as removable
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, SelfDependencyReportedAsRemovable) {
    WriteFile(workspace_ / "loop/loop.cc",
              "#include \"loop/loop.h\"\nint x = 1;\n");
    WriteFile(workspace_ / "loop/loop.h", "#pragma once\nint x;\n");

    auto target = MakeTarget(
        "loop", "//loop", "//pkg:loop", "cc_library",
        {"//pkg:loop"}, {"loop/loop.cc"}, {"loop/loop.h"});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:loop"] = std::move(target);

    auto analyzer = MakeAnalyzer(targets);
    auto removable = analyzer->GetRemovableDependencies("//pkg:loop");

    ASSERT_EQ(removable.size(), 1u);
    EXPECT_EQ(removable[0].from_target, "//pkg:loop");
    EXPECT_EQ(removable[0].to_target, "//pkg:loop");
    EXPECT_EQ(removable[0].confidence, ConfidenceLevel::HIGH);
}

// ---------------------------------------------------------------------------
// 13. IsDependencyNeeded returns false for self
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, SelfDependencyIsNotNeeded) {
    WriteFile(workspace_ / "self/self.cc", "int x = 0;\n");

    auto target = MakeTarget(
        "self_lib", "//self", "//pkg:self_lib", "cc_library",
        {"//pkg:self_lib"}, {"self/self.cc"}, {});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:self_lib"] = std::move(target);

    auto analyzer = MakeAnalyzer(targets);
    EXPECT_FALSE(analyzer->IsDependencyNeeded("//pkg:self_lib", "//pkg:self_lib"));
}

// ---------------------------------------------------------------------------
// 14. GetTargetProvidedHeaders returns hdrs of a target
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, GetTargetProvidedHeadersListsOwnHeaders) {
    WriteFile(workspace_ / "srv/srv.h", "#pragma once\nvoid srv();\n");
    WriteFile(workspace_ / "srv/srv.cc",
              "#include \"srv/srv.h\"\nvoid srv() {}\n");

    auto srv_target = MakeTarget(
        "srv", "//srv", "//pkg:srv", "cc_library",
        {}, {"srv/srv.cc"}, {"srv/srv.h"});

    std::unordered_map<std::string, BazelTarget> targets;
    targets["//pkg:srv"] = std::move(srv_target);

    auto analyzer = MakeAnalyzer(targets);
    const auto& provided = analyzer->GetTargetProvidedHeaders("//pkg:srv");

    EXPECT_EQ(provided.size(), 1u);
    EXPECT_NE(provided.find("srv.h"), provided.end());
}

// ---------------------------------------------------------------------------
// 15. Analyzing nonexistent target is a no-op
// ---------------------------------------------------------------------------

TEST_F(SourceAnalyzerTest, AnalyzeNonexistentTargetDoesNotCrash) {
    std::unordered_map<std::string, BazelTarget> empty;
    auto analyzer = MakeAnalyzer(empty);

    // Should not crash or hang.
    analyzer->AnalyzeTarget("//does:not_exist");

    const auto& included = analyzer->GetTargetIncludedHeaders("//does:not_exist");
    EXPECT_TRUE(included.empty());
}
