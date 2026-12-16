#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include "parser/AdvancedBazelQueryParser.h"

namespace fs = std::filesystem;

TEST(ParserTest, NonZeroBazelExitProducesNoTargetsAndParseErrors) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("bazel_parser_test_" + std::to_string(stamp));
    fs::create_directories(root);
    { std::ofstream(root / "WORKSPACE") << ""; }
    AdvancedBazelQueryParser parser(root.string(), "/usr/bin/false", "//...");
    auto targets = parser.ParseWorkspace();
    EXPECT_TRUE(targets.empty());
    EXPECT_GT(parser.GetParseStatistics().parse_errors, 0u);
    std::error_code ec;
    fs::remove_all(root, ec);
}
