#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "parser/AdvancedBazelQueryParser.h"

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

int ReadEnvInt(const char* name, int default_value) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return default_value;
    }

    try {
        return std::max(1, std::stoi(value));
    } catch (...) {
        return default_value;
    }
}

std::string ReadEnvString(const char* name, const std::string& default_value) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return default_value;
    }
    return value;
}

bool CommandExists(const std::string& command) {
    if (command.find('/') != std::string::npos) {
        std::error_code ec;
        return fs::exists(command, ec);
    }

    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        return false;
    }

    std::stringstream path_stream(path_env);
    std::string directory;
    while (std::getline(path_stream, directory, ':')) {
        std::error_code ec;
        if (fs::exists(fs::path(directory) / command, ec)) {
            return true;
        }
    }
    return false;
}

bool LooksLikeBazelWorkspace(const fs::path& workspace) {
    std::error_code ec;
    return fs::exists(workspace / "MODULE.bazel", ec) ||
           fs::exists(workspace / "WORKSPACE", ec) ||
           fs::exists(workspace / "WORKSPACE.bazel", ec);
}

std::string BuildSyntheticLabelKindOutput(int target_count) {
    std::string output;
    output.reserve(static_cast<size_t>(target_count) * 48);
    for (int index = 0; index < target_count; ++index) {
        output += "cc_library rule //bench/pkg";
        output += std::to_string(index % 64);
        output += ":lib";
        output += std::to_string(index);
        output += '\n';
    }
    return output;
}

std::string BuildSyntheticDepsOutput(int target_count, int deps_per_target, int target_index) {
    std::string output;
    output.reserve(static_cast<size_t>(deps_per_target + 2) * 40);
    output += "//bench/pkg";
    output += std::to_string(target_index % 64);
    output += ":lib";
    output += std::to_string(target_index);
    output += '\n';

    for (int offset = 1; offset <= deps_per_target; ++offset) {
        const int dep_index = (target_index + offset) % target_count;
        output += "//bench/pkg";
        output += std::to_string(dep_index % 64);
        output += ":lib";
        output += std::to_string(dep_index);
        output += '\n';
    }

    output += "@external//ignored:dep\n";
    return output;
}

template <typename Fn>
double MeasureAverageMs(int rounds, Fn&& fn) {
    const auto start = Clock::now();
    for (int round = 0; round < rounds; ++round) {
        fn();
    }
    const auto end = Clock::now();
    const auto total_ms = std::chrono::duration<double, std::milli>(end - start).count();
    return total_ms / static_cast<double>(rounds);
}

void PrintMetric(const std::string& label, double value_ms) {
    std::cout << std::left << std::setw(28) << label
              << " : " << std::fixed << std::setprecision(3)
              << value_ms << " ms\n";
}

}  // namespace

int main() {
    const int target_count = ReadEnvInt("PARSER_TARGETS", 1500);
    const int deps_per_target = ReadEnvInt("PARSER_DEPS_PER_TARGET", 8);
    const int parse_rounds = ReadEnvInt("PARSER_PARSE_ROUNDS", 10);
    const std::string workspace_path = ReadEnvString("WORKSPACE_PATH", ".");
    const std::string bazel_binary = ReadEnvString("BAZEL_BINARY", "bazel");
    const std::string target_scope = ReadEnvString("TARGET_SCOPE", "//...");
    const bool real_workspace =
        LooksLikeBazelWorkspace(workspace_path) && CommandExists(bazel_binary);

    AdvancedBazelQueryParser parser(workspace_path, bazel_binary, target_scope);

    std::cout << "Parser micro-benchmark\n";
    std::cout << "mode=" << (real_workspace ? "real-bazel" : "synthetic")
              << " targets=" << target_count
              << " deps_per_target=" << deps_per_target
              << " parse_rounds=" << parse_rounds << "\n\n";

    if (real_workspace) {
        AdvancedBazelQueryParser::ClearWorkspaceCache();
        const double cold_parse_ms = MeasureAverageMs(1, [&]() {
            auto targets = parser.ParseWorkspace();
            volatile size_t sink = targets.size();
            (void)sink;
        });

        const double cached_parse_ms = MeasureAverageMs(parse_rounds, [&]() {
            AdvancedBazelQueryParser cached_parser(workspace_path, bazel_binary, target_scope);
            auto targets = cached_parser.ParseWorkspace();
            volatile size_t sink = targets.size();
            (void)sink;
        });

        PrintMetric("Real Bazel parse", cold_parse_ms);
        PrintMetric("Cached parser hit", cached_parse_ms);
        return 0;
    }

    const std::string label_kind_output = BuildSyntheticLabelKindOutput(target_count);
    std::vector<std::string> label_kind_lines = parser.SplitLines(label_kind_output);

    const double split_lines_ms = MeasureAverageMs(parse_rounds, [&]() {
        auto lines = parser.SplitLines(label_kind_output);
        volatile size_t sink = lines.size();
        (void)sink;
    });

    const double label_kind_parse_ms = MeasureAverageMs(parse_rounds, [&]() {
        std::unordered_map<std::string, BazelTarget> targets;
        targets.reserve(label_kind_lines.size());
        for (const auto& line : label_kind_lines) {
            BazelTarget target = parser.ParseTargetFromLabelKind(line);
            if (!target.empty()) {
                targets.emplace(target.full_label, std::move(target));
            }
        }
        volatile size_t sink = targets.size();
        (void)sink;
    });

    const double dependency_parse_ms = MeasureAverageMs(parse_rounds, [&]() {
        size_t dep_count = 0;
        for (int index = 0; index < target_count; ++index) {
            const std::string target_label =
                "//bench/pkg" + std::to_string(index % 64) + ":lib" + std::to_string(index);
            auto deps = parser.ExtractDependencies(
                target_label,
                BuildSyntheticDepsOutput(target_count, deps_per_target, index));
            dep_count += deps.size();
        }
        volatile size_t sink = dep_count;
        (void)sink;
    });

    const double label_to_path_ms = MeasureAverageMs(parse_rounds, [&]() {
        size_t path_size = 0;
        for (const auto& line : label_kind_lines) {
            BazelTarget target = parser.ParseTargetFromLabelKind(line);
            path_size += target.path.size();
        }
        volatile size_t sink = path_size;
        (void)sink;
    });

    PrintMetric("Split label_kind lines", split_lines_ms);
    PrintMetric("Parse label_kind", label_kind_parse_ms);
    PrintMetric("Parse deps output", dependency_parse_ms);
    PrintMetric("Convert label paths", label_to_path_ms);

    return 0;
}
