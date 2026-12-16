#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "parser/AdvancedBazelQueryParser.h"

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

TempWorkspace MakeFakeBazelWorkspace(const std::string& prefix) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path root =
        fs::temp_directory_path() / ("bazel_parser_" + prefix + "_" + std::to_string(stamp));
    fs::create_directories(root);
    { std::ofstream(root / "WORKSPACE") << "workspace(name = \"fake\")\n"; }
    const fs::path fake_bazel = root / "fake_bazel";
    {
        std::ofstream script(fake_bazel);
        script << kFakeBazelScript;
    }
    fs::permissions(fake_bazel,
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
    return TempWorkspace(std::move(root));
}

}  // namespace

TEST(ParserTest, NonZeroBazelExitProducesNoTargetsAndParseErrors) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("bazel_parser_test_" + std::to_string(stamp));
    fs::create_directories(root);
    { std::ofstream(root / "WORKSPACE") << ""; }
    AdvancedBazelQueryParser parser(root.string(), "/usr/bin/false", "//...", false, {}, 0);
    auto targets = parser.ParseWorkspace();
    EXPECT_TRUE(targets.empty());
    EXPECT_GT(parser.GetParseStatistics().parse_errors, 0u);
    std::error_code ec;
    fs::remove_all(root, ec);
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
