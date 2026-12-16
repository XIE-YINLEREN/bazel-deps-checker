#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include "parser/AdvancedBazelQueryParser.h"
#include "runtime/BazelAnalyzerSDK.h"

namespace fs = std::filesystem;

namespace {

struct TempWorkspace {
    fs::path root;
    explicit TempWorkspace(fs::path path) : root(std::move(path)) {}
    ~TempWorkspace() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

const char* const kFakeBazelScript = R"(#!/bin/sh
if [ "$1" = "--version" ]; then
  echo "bazel fake 1.0"
  exit 0
fi
if [ "$1" = "info" ] && [ "$2" = "workspace" ]; then
  pwd
  exit 0
fi
if [ "$1" = "query" ]; then
  case "$2" in
    'kind("cc_.* rule",'*)
      printf '%s\n' \
        'cc_library rule //app:lib' \
        'cc_test rule //app:lib_test' \
        'cc_test rule //app:smoke' \
        'cc_library rule //app:helper_test' \
        'cc_library rule //excluded:pkg' \
        'cc_binary rule //tool:runner'
      exit 0
      ;;
  esac
  label=$(printf '%s\n' "$2" | sed -n 's/^kind("\.\* rule", \([^)]*\)).*/\1/p' | head -n 1)
  if [ -n "$label" ]; then
    echo "cc_library rule $label"
    exit 0
  fi
fi
exit 1
)";

const char* const kPartialSuccessQueryBazelScript = R"(#!/bin/sh
if [ "$1" = "--version" ]; then
  echo "bazel fake 1.0"
  exit 0
fi
if [ "$1" = "info" ] && [ "$2" = "workspace" ]; then
  pwd
  exit 0
fi
if [ "$1" = "query" ]; then
  case "$2" in
    'kind("cc_.* rule",'*)
      printf '%s\n' 'cc_library rule //partial:lib'
      exit 3
      ;;
  esac
  label=$(printf '%s\n' "$2" | sed -n 's/^kind("\.\* rule", \([^)]*\)).*/\1/p' | head -n 1)
  if [ -n "$label" ]; then
    echo "cc_library rule $label"
    exit 0
  fi
fi
exit 1
)";

const char* const kHardFailureQueryBazelScript = R"(#!/bin/sh
if [ "$1" = "--version" ]; then
  echo "bazel fake 1.0"
  exit 0
fi
if [ "$1" = "info" ] && [ "$2" = "workspace" ]; then
  pwd
  exit 0
fi
if [ "$1" = "query" ]; then
  exit 7
fi
exit 1
)";

const char* const kEmptyWorkspaceBazelScript = R"(#!/bin/sh
if [ "$1" = "--version" ]; then
  echo "bazel fake 1.0"
  exit 0
fi
if [ "$1" = "info" ] && [ "$2" = "workspace" ]; then
  pwd
  exit 0
fi
if [ "$1" = "query" ]; then
  exit 0
fi
exit 1
)";

const char* const kValidationExit3BazelScript = R"(#!/bin/sh
if [ "$1" = "--version" ]; then
  echo "bazel fake 1.0"
  exit 3
fi
if [ "$1" = "info" ] && [ "$2" = "workspace" ]; then
  pwd
  exit 0
fi
if [ "$1" = "query" ]; then
  exit 0
fi
exit 1
)";

void WriteExecutableScript(const fs::path& path, const std::string& content) {
    {
        std::ofstream script(path);
        script << content;
    }
    fs::permissions(path,
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
}

TempWorkspace MakeFakeBazelWorkspaceWithScript(const std::string& prefix,
                                               const std::string& script) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path root =
        fs::temp_directory_path() / ("bazel_parser_" + prefix + "_" + std::to_string(stamp));
    fs::create_directories(root);
    { std::ofstream(root / "WORKSPACE") << "workspace(name = \"fake\")\n"; }
    WriteExecutableScript(root / "fake_bazel", script);
    return TempWorkspace(std::move(root));
}

TempWorkspace MakeFakeBazelWorkspace(const std::string& prefix) {
    return MakeFakeBazelWorkspaceWithScript(prefix, kFakeBazelScript);
}

}  // namespace

TEST(ParserTest, NonZeroBazelExitThrowsAndDoesNotCache) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("bazel_parser_test_" + std::to_string(stamp));
    fs::create_directories(root);
    { std::ofstream(root / "WORKSPACE") << ""; }
    AdvancedBazelQueryParser::ClearWorkspaceCache();
    AdvancedBazelQueryParser parser(root.string(), "/usr/bin/false", "//...", false, {}, 0);
    EXPECT_THROW((void)parser.ParseWorkspace(), std::runtime_error);
    EXPECT_GT(parser.GetParseStatistics().parse_errors, 0u);
    EXPECT_EQ(AdvancedBazelQueryParser::GetWorkspaceCacheSize(), 0u);

    // Retrying must not return a cached empty result.
    EXPECT_THROW((void)parser.ParseWorkspace(), std::runtime_error);
    EXPECT_EQ(AdvancedBazelQueryParser::GetWorkspaceCacheSize(), 0u);
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(ParserTest, PartialSuccessExitCodeThreeReturnsTargets) {
    TempWorkspace workspace =
        MakeFakeBazelWorkspaceWithScript("partial", kPartialSuccessQueryBazelScript);
    AdvancedBazelQueryParser::ClearWorkspaceCache();
    AdvancedBazelQueryParser parser(workspace.root.string(),
                                    (workspace.root / "fake_bazel").string(),
                                    "//...", false, {}, 0);

    const auto targets = parser.ParseWorkspace();
    EXPECT_EQ(targets.size(), 1u);
    EXPECT_EQ(targets.count("//partial:lib"), 1u);
    EXPECT_GT(parser.GetParseStatistics().parse_errors, 0u);
}

TEST(ParserTest, ExitCodeSevenQueryFailsObservablyWithoutCaching) {
    TempWorkspace workspace =
        MakeFakeBazelWorkspaceWithScript("exit7", kHardFailureQueryBazelScript);
    AdvancedBazelQueryParser::ClearWorkspaceCache();
    AdvancedBazelQueryParser parser(workspace.root.string(),
                                    (workspace.root / "fake_bazel").string(),
                                    "//...", false, {}, 0);

    bool threw = false;
    try {
        (void)parser.ParseWorkspace();
    } catch (const std::runtime_error& error) {
        threw = true;
        const std::string message = error.what();
        EXPECT_NE(message.find("exit code 7"), std::string::npos) << message;
    }
    EXPECT_TRUE(threw);
    EXPECT_GT(parser.GetParseStatistics().parse_errors, 0u);
    EXPECT_EQ(AdvancedBazelQueryParser::GetWorkspaceCacheSize(), 0u);
}

TEST(ParserTest, FailedParseIsNotCachedAndNextParseRetries) {
    TempWorkspace workspace =
        MakeFakeBazelWorkspaceWithScript("retry", kHardFailureQueryBazelScript);
    const fs::path bazel_path = workspace.root / "fake_bazel";
    AdvancedBazelQueryParser::ClearWorkspaceCache();
    AdvancedBazelQueryParser parser(workspace.root.string(), bazel_path.string(),
                                    "//...", false, {}, 0);

    EXPECT_THROW((void)parser.ParseWorkspace(), std::runtime_error);
    EXPECT_EQ(AdvancedBazelQueryParser::GetWorkspaceCacheSize(), 0u);

    // Fixing the Bazel binary must be picked up on the next call instead of
    // returning a cached empty result from the previous failure.
    WriteExecutableScript(bazel_path, kFakeBazelScript);
    const auto targets = parser.ParseWorkspace();
    EXPECT_EQ(parser.GetParseStatistics().cache_hits, 0u);
    EXPECT_EQ(targets.count("//app:lib"), 1u);
    EXPECT_EQ(targets.count("//app:lib_test"), 0u);
}

TEST(ParserTest, EmptySuccessfulWorkspaceReturnsEmptyWithoutError) {
    TempWorkspace workspace =
        MakeFakeBazelWorkspaceWithScript("empty", kEmptyWorkspaceBazelScript);
    const std::string bazel_binary = (workspace.root / "fake_bazel").string();
    AdvancedBazelQueryParser::ClearWorkspaceCache();

    AdvancedBazelQueryParser parser(workspace.root.string(), bazel_binary, "//...", false, {}, 0);
    const auto targets = parser.ParseWorkspace();
    EXPECT_TRUE(targets.empty());
    EXPECT_EQ(parser.GetParseStatistics().parse_errors, 0u);
    EXPECT_EQ(parser.GetParseStatistics().targets_parsed, 0u);
    EXPECT_EQ(AdvancedBazelQueryParser::GetWorkspaceCacheSize(), 1u);

    AdvancedBazelQueryParser cached_parser(workspace.root.string(), bazel_binary,
                                           "//...", false, {}, 0);
    const auto cached_targets = cached_parser.ParseWorkspace();
    EXPECT_TRUE(cached_targets.empty());
    EXPECT_EQ(cached_parser.GetParseStatistics().cache_hits, 1u);
}

TEST(ParserTest, ValidationCommandsDoNotAcceptExitCodeThree) {
    TempWorkspace workspace =
        MakeFakeBazelWorkspaceWithScript("validation3", kValidationExit3BazelScript);
    AdvancedBazelQueryParser::ClearWorkspaceCache();
    AdvancedBazelQueryParser parser(workspace.root.string(),
                                    (workspace.root / "fake_bazel").string(),
                                    "//...", false, {}, 0);

    EXPECT_THROW((void)parser.ParseWorkspace(), std::runtime_error);
    EXPECT_EQ(AdvancedBazelQueryParser::GetWorkspaceCacheSize(), 0u);
}

TEST(ParserTest, MatchesTargetPattern) {
    EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/..."));
    EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo:lib", "//foo/..."));
    EXPECT_FALSE(AdvancedBazelQueryParser::MatchesTargetPattern("//foobar:lib", "//foo/..."));
    EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/bar:*"));
    EXPECT_FALSE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/bar:other"));
    EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//foo/bar:lib"));
    EXPECT_TRUE(AdvancedBazelQueryParser::MatchesTargetPattern("//foo/bar:lib", "//..."));
}

TEST(ParserTest, FilteringExcludesTestsAndExcludePatternsConsistentlyAcrossCache) {
    TempWorkspace workspace = MakeFakeBazelWorkspace("filter");
    const std::string workspace_path = workspace.root.string();
    const std::string bazel_binary = (workspace.root / "fake_bazel").string();

    AdvancedBazelQueryParser default_parser(workspace_path, bazel_binary, "//...");
    const auto default_targets = default_parser.ParseWorkspace();
    EXPECT_EQ(default_targets.count("//app:lib"), 1u);
    EXPECT_EQ(default_targets.count("//tool:runner"), 1u);
    EXPECT_EQ(default_targets.count("//excluded:pkg"), 1u);
    EXPECT_EQ(default_targets.count("//app:lib_test"), 0u);
    EXPECT_EQ(default_targets.count("//app:smoke"), 0u);
    EXPECT_EQ(default_targets.count("//app:helper_test"), 0u);

    // Different include_tests value must not reuse the filtered default cache entry.
    AdvancedBazelQueryParser tests_parser(workspace_path, bazel_binary, "//...", true);
    const auto test_targets = tests_parser.ParseWorkspace();
    EXPECT_EQ(tests_parser.GetParseStatistics().cache_hits, 0u);
    EXPECT_EQ(test_targets.count("//app:lib_test"), 1u);
    EXPECT_EQ(test_targets.count("//app:smoke"), 1u);
    EXPECT_EQ(test_targets.count("//app:helper_test"), 1u);
    EXPECT_EQ(test_targets.count("//excluded:pkg"), 1u);

    // Different exclude patterns must not reuse the unfiltered cache entry.
    AdvancedBazelQueryParser excluded_parser(
        workspace_path, bazel_binary, "//...", true, {"//excluded/..."});
    const auto excluded_targets = excluded_parser.ParseWorkspace();
    EXPECT_EQ(excluded_parser.GetParseStatistics().cache_hits, 0u);
    EXPECT_EQ(excluded_targets.count("//excluded:pkg"), 0u);
    EXPECT_EQ(excluded_targets.count("//app:lib"), 1u);
    EXPECT_EQ(excluded_targets.count("//app:lib_test"), 1u);
    EXPECT_EQ(excluded_targets.count("//app:smoke"), 1u);
    EXPECT_EQ(excluded_targets.size(), 5u);

    // Reusing the filtered cache entry must keep the same filtering.
    AdvancedBazelQueryParser excluded_cached_parser(
        workspace_path, bazel_binary, "//...", true, {"//excluded/..."});
    const auto cached_targets = excluded_cached_parser.ParseWorkspace();
    EXPECT_EQ(excluded_cached_parser.GetParseStatistics().cache_hits, 1u);
    EXPECT_EQ(cached_targets.count("//excluded:pkg"), 0u);
    EXPECT_EQ(cached_targets.count("//app:lib_test"), 1u);
    EXPECT_EQ(cached_targets.size(), excluded_targets.size());
}

TEST(BazelAnalyzerSDKTest, FailedParsePropagatesAndDoesNotCacheDependencyContext) {
    TempWorkspace workspace =
        MakeFakeBazelWorkspaceWithScript("sdk_failure", kHardFailureQueryBazelScript);
    const fs::path bazel_path = workspace.root / "fake_bazel";
    BazelAnalyzerSDK::ClearDependencyContextCache();

    CommandLineArgs args;
    args.workspace_path = workspace.root.string();
    args.bazel_binary = bazel_path.string();
    args.target_scope = "//...";
    args.retry_count = 0;
    args.execute_function = ExecuteFunction::CYCLIC_DEPENDENCY_DETECTION;

    BazelAnalyzerSDK sdk(args);
    EXPECT_THROW((void)sdk.renderReport(OutputFormat::JSON), std::runtime_error);
    EXPECT_EQ(BazelAnalyzerSDK::GetDependencyContextCacheSize(), 0u);

    // A later retry after the Bazel failure is fixed must perform real analysis.
    WriteExecutableScript(bazel_path, kFakeBazelScript);
    const std::string report = sdk.renderReport(OutputFormat::JSON);
    EXPECT_FALSE(report.empty());
    EXPECT_EQ(BazelAnalyzerSDK::GetDependencyContextCacheSize(), 1u);
}
