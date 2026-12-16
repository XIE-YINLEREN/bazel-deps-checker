#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "analysis/BuildTimeAnalyzer.h"

namespace fs = std::filesystem;

namespace {
struct TempWorkspace {
    fs::path root;
    fs::path original_cwd;
    ~TempWorkspace() {
        std::error_code ec;
        if (!original_cwd.empty()) fs::current_path(original_cwd, ec);
        fs::remove_all(root, ec);
    }
};
}  // namespace

TEST(BuildTimeAnalyzerTest, RunFullAnalysisWithExistingProfileDoesNotDeadlockAndParsesMemory) {
    TempWorkspace ws;
    ws.original_cwd = fs::current_path();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    ws.root = fs::temp_directory_path() / ("bazel_build_time_test_" + std::to_string(stamp));
    fs::create_directories(ws.root);

    std::ofstream fake_bazel(ws.root / "fake_bazel");
    fake_bazel << "#!/bin/sh\nexit 0\n";
    fake_bazel.close();
    fs::permissions(ws.root / "fake_bazel",
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);

    std::ofstream profile(ws.root / "profile_detailed.json");
    profile << R"({"traceEvents":[
      {"name":"memory usage 10 MB","cat":"other","ph":"X","ts":0,"dur":2000000,"pid":1,"tid":1},
      {"name":"ACTION //pkg:lib compile","cat":"action","ph":"X","ts":0,"dur":3000000,"pid":1,"tid":1}
    ]})";
    profile.close();

    fs::current_path(ws.root);
    bazel_analyzer::BuildTimeAnalyzer analyzer(ws.root.string(), (ws.root / "fake_bazel").string());
    auto result = analyzer.RunFullAnalysis({}, false);

    EXPECT_TRUE(result.success) << result.error_message;
    EXPECT_EQ(result.stats.peak_memory_usage, 10240u);
}
