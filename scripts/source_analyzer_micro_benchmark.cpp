#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct SyntheticTarget {
    std::string name;
    std::vector<std::string> deps;
    std::vector<std::string> srcs;
    std::vector<std::string> hdrs;
};

struct TargetAnalysis {
    std::unordered_set<std::string> included_headers;
    std::unordered_set<std::string> provided_headers;
};

struct SyntheticWorkspace {
    fs::path root;
    std::unordered_map<std::string, SyntheticTarget> targets;
};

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

std::string FileName(const std::string& path) {
    return fs::path(path).filename().string();
}

void WriteFile(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path);
    out << content;
}

bool IsHeaderExtension(const std::string& path) {
    const std::string ext = fs::path(path).extension().string();
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx";
}

void ExtractIncludesFromLine(const std::string& line, std::unordered_set<std::string>& includes) {
    const size_t include_pos = line.find("#include");
    if (include_pos == std::string::npos) {
        return;
    }

    const size_t first_quote = line.find('"', include_pos);
    if (first_quote != std::string::npos) {
        const size_t second_quote = line.find('"', first_quote + 1);
        if (second_quote != std::string::npos && second_quote > first_quote + 1) {
            includes.insert(line.substr(first_quote + 1, second_quote - first_quote - 1));
        }
        return;
    }

    const size_t first_angle = line.find('<', include_pos);
    if (first_angle != std::string::npos) {
        const size_t second_angle = line.find('>', first_angle + 1);
        if (second_angle != std::string::npos && second_angle > first_angle + 1) {
            includes.insert(line.substr(first_angle + 1, second_angle - first_angle - 1));
        }
    }
}

std::unordered_set<std::string> ParseIncludesFromFile(const fs::path& path) {
    std::unordered_set<std::string> includes;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        ExtractIncludesFromLine(line, includes);
    }
    return includes;
}

SyntheticWorkspace BuildSyntheticWorkspace(
    const fs::path& workspace_root,
    int target_count,
    int deps_per_target,
    int sources_per_target) {
    SyntheticWorkspace workspace;
    workspace.root = workspace_root;
    workspace.targets.reserve(static_cast<size_t>(target_count));

    for (int index = 0; index < target_count; ++index) {
        const std::string lib_name = "lib" + std::to_string(index);
        const std::string target_label = "//bench:" + lib_name;

        SyntheticTarget target;
        target.name = target_label;
        target.deps.reserve(static_cast<size_t>(deps_per_target));
        target.hdrs.reserve(static_cast<size_t>(sources_per_target));
        target.srcs.reserve(static_cast<size_t>(sources_per_target));

        for (int dep_offset = 1; dep_offset <= deps_per_target; ++dep_offset) {
            const int dep_index = (index + dep_offset) % target_count;
            target.deps.push_back("//bench:lib" + std::to_string(dep_index));
        }

        for (int source_index = 0; source_index < sources_per_target; ++source_index) {
            const std::string header_rel =
                "include/" + lib_name + "/public_" + std::to_string(source_index) + ".h";
            const std::string source_rel =
                "src/" + lib_name + "/source_" + std::to_string(source_index) + ".cc";

            std::string header_body =
                "#pragma once\n"
                "#include \"shared/common_" + std::to_string((index + source_index) % target_count) + ".h\"\n";

            if (deps_per_target > 0) {
                const int direct_dep_index = (index + 1) % target_count;
                header_body +=
                    "#include \"include/lib" + std::to_string(direct_dep_index) +
                    "/public_0.h\"\n";
            }

            std::string source_body = "#include \"" + header_rel + "\"\n";
            const int used_dep_count = std::max(1, deps_per_target / 2);
            for (int dep_offset = 1; dep_offset <= used_dep_count; ++dep_offset) {
                const int dep_index = (index + dep_offset) % target_count;
                source_body +=
                    "#include \"include/lib" + std::to_string(dep_index) + "/public_0.h\"\n";
            }
            source_body += "\nint " + lib_name + "_symbol_" + std::to_string(source_index) +
                           "() { return " + std::to_string(index + source_index) + "; }\n";

            WriteFile(workspace_root / header_rel, header_body);
            WriteFile(workspace_root / source_rel, source_body);

            target.hdrs.push_back(header_rel);
            target.srcs.push_back(source_rel);
        }

        workspace.targets.emplace(target_label, std::move(target));
    }

    for (int index = 0; index < target_count; ++index) {
        const std::string shared_rel = "shared/common_" + std::to_string(index) + ".h";
        std::string shared_body = "#pragma once\n";
        if (target_count > 1) {
            const int next_index = (index + 1) % target_count;
            shared_body += "#include \"shared/common_" + std::to_string(next_index) + ".h\"\n";
        }
        WriteFile(workspace_root / shared_rel, shared_body);
    }

    return workspace;
}

std::unordered_map<std::string, std::unordered_set<std::string>> BuildProviderIndex(
    const SyntheticWorkspace& workspace) {
    std::unordered_map<std::string, std::unordered_set<std::string>> providers;
    for (const auto& [target_name, target] : workspace.targets) {
        for (const auto& header : target.hdrs) {
            providers[FileName(header)].insert(target_name);
        }
        for (const auto& source : target.srcs) {
            if (IsHeaderExtension(source)) {
                providers[FileName(source)].insert(target_name);
            }
        }
    }
    return providers;
}

TargetAnalysis AnalyzeTarget(const SyntheticWorkspace& workspace, const SyntheticTarget& target) {
    TargetAnalysis analysis;
    for (const auto& header : target.hdrs) {
        analysis.provided_headers.insert(FileName(header));
    }

    auto parse_file = [&](const std::string& relative_path) {
        auto includes = ParseIncludesFromFile(workspace.root / relative_path);
        for (const auto& include : includes) {
            analysis.included_headers.insert(FileName(include));
        }
    };

    for (const auto& header : target.hdrs) {
        parse_file(header);
    }
    for (const auto& source : target.srcs) {
        parse_file(source);
    }
    return analysis;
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
    const int target_count = ReadEnvInt("TARGETS", 120);
    const int deps_per_target = ReadEnvInt("DEPS_PER_TARGET", 6);
    const int sources_per_target = ReadEnvInt("SOURCES_PER_TARGET", 3);
    const int cold_rounds = ReadEnvInt("COLD_ROUNDS", 5);
    const int warm_rounds = ReadEnvInt("WARM_ROUNDS", 20);

    const fs::path workspace_root =
        fs::temp_directory_path() /
        ("bazel-deps-source-bench-" +
         std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now().time_since_epoch())
                            .count()));
    fs::create_directories(workspace_root);

    const auto workspace = BuildSyntheticWorkspace(
        workspace_root, target_count, deps_per_target, sources_per_target);
    const auto providers = BuildProviderIndex(workspace);

    std::vector<std::string> target_names;
    target_names.reserve(workspace.targets.size());
    for (const auto& [target_name, _] : workspace.targets) {
        target_names.push_back(target_name);
    }

    std::cout << "SourceAnalyzer synthetic micro-benchmark\n";
    std::cout << "targets=" << target_count
              << " deps_per_target=" << deps_per_target
              << " sources_per_target=" << sources_per_target
              << " cold_rounds=" << cold_rounds
              << " warm_rounds=" << warm_rounds << "\n\n";

    const double cold_analyze_ms = MeasureAverageMs(cold_rounds, [&]() {
        std::unordered_map<std::string, TargetAnalysis> analyses;
        analyses.reserve(workspace.targets.size());
        for (const auto& [target_name, target] : workspace.targets) {
            analyses.emplace(target_name, AnalyzeTarget(workspace, target));
        }
        volatile size_t sink = analyses.size();
        (void)sink;
    });

    std::unordered_map<std::string, TargetAnalysis> analyses;
    analyses.reserve(workspace.targets.size());
    for (const auto& [target_name, target] : workspace.targets) {
        analyses.emplace(target_name, AnalyzeTarget(workspace, target));
    }

    const double dependency_check_ms = MeasureAverageMs(warm_rounds, [&]() {
        size_t needed_count = 0;
        for (const auto& [target_name, target] : workspace.targets) {
            const auto& target_analysis = analyses[target_name];
            for (const auto& dependency : target.deps) {
                bool needed = false;
                for (const auto& header : target_analysis.included_headers) {
                    const auto provider_it = providers.find(header);
                    if (provider_it != providers.end() &&
                        provider_it->second.find(dependency) != provider_it->second.end()) {
                        needed = true;
                        break;
                    }
                }
                if (needed) {
                    ++needed_count;
                }
            }
        }
        volatile size_t sink = needed_count;
        (void)sink;
    });

    const double removable_scan_ms = MeasureAverageMs(warm_rounds, [&]() {
        size_t removable_count = 0;
        for (const auto& [target_name, target] : workspace.targets) {
            const auto& target_analysis = analyses[target_name];
            for (const auto& dependency : target.deps) {
                bool needed = false;
                for (const auto& header : target_analysis.included_headers) {
                    const auto provider_it = providers.find(header);
                    if (provider_it != providers.end() &&
                        provider_it->second.find(dependency) != provider_it->second.end()) {
                        needed = true;
                        break;
                    }
                }
                if (!needed) {
                    ++removable_count;
                }
            }
        }
        volatile size_t sink = removable_count;
        (void)sink;
    });

    const double include_parse_ms = MeasureAverageMs(warm_rounds, [&]() {
        size_t include_count = 0;
        for (const auto& [_, target] : workspace.targets) {
            for (const auto& source : target.srcs) {
                include_count += ParseIncludesFromFile(workspace.root / source).size();
            }
        }
        volatile size_t sink = include_count;
        (void)sink;
    });

    PrintMetric("Cold analyze batch", cold_analyze_ms);
    PrintMetric("Warm dependency checks", dependency_check_ms);
    PrintMetric("Warm removable scan", removable_scan_ms);
    PrintMetric("Parse source includes", include_parse_ms);

    fs::remove_all(workspace_root);
    return 0;
}
