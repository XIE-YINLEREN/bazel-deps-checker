#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include "common/WorkspaceFingerprint.h"

namespace fs = std::filesystem;

TEST(WorkspaceFingerprintTest, TracksSourcesOnlyWhenRequested) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("bazel_fp_test_" + std::to_string(stamp));
    fs::create_directories(root / "src");
    { std::ofstream(root / "WORKSPACE") << "workspace(name = \"t\")\n"; }
    { std::ofstream(root / "BUILD") << "cc_library(name = \"lib\")\n"; }
    { std::ofstream(root / "src" / "a.cc") << "int a() { return 1; }\n"; }

    const std::string build_only_1 = ComputeWorkspaceFingerprint(root.string(), false);
    const std::string with_sources_1 = ComputeWorkspaceFingerprint(root.string(), true);
    EXPECT_FALSE(build_only_1.empty());
    EXPECT_EQ(build_only_1, ComputeWorkspaceFingerprint(root.string(), false));
    EXPECT_EQ(with_sources_1, ComputeWorkspaceFingerprint(root.string(), true));

    { std::ofstream(root / "src" / "a.cc") << "int a() { return 42; }\n"; }
    EXPECT_EQ(build_only_1, ComputeWorkspaceFingerprint(root.string(), false));
    EXPECT_NE(with_sources_1, ComputeWorkspaceFingerprint(root.string(), true));

    { std::ofstream(root / "BUILD") << "cc_library(name = \"lib\", srcs = [\"src/a.cc\"])\n"; }
    EXPECT_NE(build_only_1, ComputeWorkspaceFingerprint(root.string(), false));
    std::error_code ec;
    fs::remove_all(root, ec);
}
