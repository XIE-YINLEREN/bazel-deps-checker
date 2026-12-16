#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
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

TEST(WorkspaceFingerprintTest, RelativePathsAreDeterministicAcrossWorkspaces) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root_a = fs::temp_directory_path() / ("bazel_fp_det_a_" + std::to_string(stamp));
    const fs::path root_b = fs::temp_directory_path() / ("bazel_fp_det_b_" + std::to_string(stamp));
    const auto fixed_time = fs::file_time_type::clock::now() - std::chrono::hours(1);

    const std::vector<fs::path> relative_files = {
        fs::path("WORKSPACE"),
        fs::path("BUILD"),
        fs::path("src") / "a.cc",
        fs::path("src") / "nested" / "b.h",
    };
    const std::vector<std::string> contents = {
        "workspace(name = \"t\")\n",
        "cc_library(name = \"lib\")\n",
        "int a() { return 1; }\n",
        "#pragma once\n",
    };

    for (const fs::path& root : {root_a, root_b}) {
        fs::create_directories(root / "src" / "nested");
        for (size_t index = 0; index < relative_files.size(); ++index) {
            const fs::path file_path = root / relative_files[index];
            { std::ofstream(file_path) << contents[index]; }
            std::error_code mtime_ec;
            fs::last_write_time(file_path, fixed_time, mtime_ec);
            ASSERT_FALSE(mtime_ec) << "failed to set mtime for " << file_path;
        }
    }

    const std::string fingerprint_a = ComputeWorkspaceFingerprint(root_a.string(), true);
    const std::string fingerprint_b = ComputeWorkspaceFingerprint(root_b.string(), true);
    EXPECT_FALSE(fingerprint_a.empty());
    EXPECT_EQ(fingerprint_a, fingerprint_b);
    // Different lexical spellings of the same workspace must hash identically.
    EXPECT_EQ(fingerprint_a, ComputeWorkspaceFingerprint(root_a.string() + "/", true));

    std::error_code ec;
    fs::remove_all(root_a, ec);
    fs::remove_all(root_b, ec);
}

TEST(WorkspaceFingerprintTest, SharedTrackedFileRulesMatchFingerprint) {
    for (const char* name : {"WORKSPACE", "WORKSPACE.bazel", "MODULE.bazel", "BUILD", "BUILD.bazel"}) {
        EXPECT_TRUE(IsTrackedWorkspaceFile(fs::path("pkg") / name)) << name;
    }
    for (const char* ext : {".bzl", ".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp",
                            ".hxx", ".h++", ".inc", ".inl", ".m", ".mm"}) {
        EXPECT_TRUE(IsTrackedWorkspaceFile(fs::path("pkg") / (std::string("file") + ext))) << ext;
    }
    for (const char* ext : {".txt", ".py", ".md", ".json", ".o", ".a", ""}) {
        EXPECT_FALSE(IsTrackedWorkspaceFile(fs::path("pkg") / (std::string("file") + ext))) << ext;
    }
    EXPECT_TRUE(IsTrackedWorkspaceFile(fs::path("/tmp/ws/pkg/BUILD.bazel")));
    EXPECT_FALSE(IsTrackedWorkspaceFile(fs::path("/tmp/ws/pkg/notes.txt")));
}
