#include "AdvancedBazelQueryParser.h"
#include "common/ShellQuote.h"
#include "common/WorkspaceFingerprint.h"
#include "pipe.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <future>
#include <mutex>
#include <functional>
#include <memory>
#include <thread>
#include <vector>
#include <chrono>

namespace fs = std::filesystem;

namespace {

struct ParsedWorkspaceCacheEntry {
    std::shared_ptr<std::unordered_map<std::string, BazelTarget>> targets;
    std::string fingerprint;
};

std::mutex& GetParsedWorkspaceCacheMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, ParsedWorkspaceCacheEntry>& GetParsedWorkspaceCache() {
    static std::unordered_map<std::string, ParsedWorkspaceCacheEntry> cache;
    return cache;
}

std::string BuildParserCacheKey(
    const std::string& workspace_path,
    const std::string& bazel_binary,
    const std::string& target_scope,
    bool include_tests,
    const std::vector<std::string>& exclude_patterns,
    int retry_count) {
    std::string key = workspace_path + '\n' + bazel_binary + '\n' + target_scope + '\n' +
                      (include_tests ? "1" : "0") + '\n' + std::to_string(retry_count) + '\n' +
                      std::to_string(exclude_patterns.size());
    for (const auto& pattern : exclude_patterns) {
        key += '\n';
        key += pattern;
    }
    return key;
}

bool IsQueryCommand(const std::string& command) {
    if (command.compare(0, 5, "query") != 0) {
        return false;
    }
    return command.size() == 5 ||
           std::isspace(static_cast<unsigned char>(command[5])) != 0;
}

}  // namespace

void AdvancedBazelQueryParser::ClearWorkspaceCache() {
    std::lock_guard<std::mutex> lock(GetParsedWorkspaceCacheMutex());
    GetParsedWorkspaceCache().clear();
}

size_t AdvancedBazelQueryParser::GetWorkspaceCacheSize() {
    std::lock_guard<std::mutex> lock(GetParsedWorkspaceCacheMutex());
    return GetParsedWorkspaceCache().size();
}

ParseStatistics AdvancedBazelQueryParser::GetParseStatistics() const {
    return parse_stats_;
}

void AdvancedBazelQueryParser::ResetParseStatistics() {
    parse_stats_ = ParseStatistics{};
}

AdvancedBazelQueryParser::AdvancedBazelQueryParser(
    const std::string& workspace_path,
    const std::string& bazel_binary,
    const std::string& target_scope,
    bool include_tests,
    const std::vector<std::string>& exclude_patterns,
    int retry_count)
    : workspace_path(workspace_path),
      bazel_binary(bazel_binary),
      target_scope(target_scope.empty() ? "//..." : target_scope),
      include_tests_(include_tests),
      exclude_patterns_(exclude_patterns),
      retry_count_(retry_count) {
    query_etr_command = " --keep_going --incompatible_disallow_empty_glob=false ";
}

bool AdvancedBazelQueryParser::MatchesTargetPattern(const std::string& label,
                                                     const std::string& pattern) {
    if (pattern == "//...") {
        return label.rfind("//", 0) == 0;
    }

    const std::string recursive_suffix = "/...";
    if (pattern.size() > recursive_suffix.size() &&
        pattern.compare(pattern.size() - recursive_suffix.size(),
                        recursive_suffix.size(), recursive_suffix) == 0) {
        const std::string prefix = pattern.substr(0, pattern.size() - recursive_suffix.size());
        if (label == prefix) {
            return true;
        }
        return label.rfind(prefix + "/", 0) == 0 ||
               label.rfind(prefix + ":", 0) == 0;
    }

    const std::string package_wildcard = ":*";
    const size_t wildcard_pos = pattern.find(package_wildcard);
    if (wildcard_pos != std::string::npos) {
        const std::string prefix = pattern.substr(0, wildcard_pos);
        return label.rfind(prefix + ":", 0) == 0;
    }

    return label == pattern;
}

void AdvancedBazelQueryParser::FilterTargets(
    std::unordered_map<std::string, BazelTarget>& targets) const {
    for (auto it = targets.begin(); it != targets.end();) {
        const BazelTarget& target = it->second;
        bool should_remove = false;
        if (!include_tests_) {
            const bool is_test_rule = target.rule_type.find("test") != std::string::npos;
            const bool is_test_name = target.name.size() >= 5 &&
                target.name.compare(target.name.size() - 5, 5, "_test") == 0;
            if (is_test_rule || is_test_name) {
                should_remove = true;
            }
        }
        if (!should_remove) {
            for (const auto& pattern : exclude_patterns_) {
                if (MatchesTargetPattern(target.full_label, pattern)) {
                    should_remove = true;
                    break;
                }
            }
        }
        if (should_remove) {
            it = targets.erase(it);
        } else {
            ++it;
        }
    }
}

std::unordered_map<std::string, BazelTarget> AdvancedBazelQueryParser::ParseWorkspace() {
    const auto start_time = std::chrono::high_resolution_clock::now();
    const size_t errors_before = parse_stats_.parse_errors;

    std::unordered_map<std::string, BazelTarget> targets;
    const std::string cache_key = BuildParserCacheKey(
        workspace_path, bazel_binary, target_scope, include_tests_, exclude_patterns_, retry_count_);
    const std::string fingerprint = ComputeWorkspaceFingerprint(workspace_path, false);

    {
        std::lock_guard<std::mutex> lock(GetParsedWorkspaceCacheMutex());
        auto& cache = GetParsedWorkspaceCache();
        auto it = cache.find(cache_key);
        if (it != cache.end() && it->second.fingerprint == fingerprint && it->second.targets) {
            LOG_INFO("Reusing cached parsed workspace targets");
            parse_stats_.cache_hits++;
            auto cached_targets = *it->second.targets;
            FilterTargets(cached_targets);
            return cached_targets;
        }
    }

    bool parse_failed = false;
    std::string failure_message;

    try {
        if (!ValidateBazelEnvironment()) {
            parse_stats_.parse_errors++;
            throw std::runtime_error("Bazel environment validation failed");
        }

        // 优先尝试一次性查询
        targets = ParseWithComprehensiveQuery();
        parse_stats_.strategy_used = "comprehensive";

    } catch (const std::exception& e) {
        LOG_WARN("Comprehensive query failed: " + std::string(e.what()) +
                 ", falling back to concurrent queries");
        parse_stats_.parse_errors++;
        failure_message = e.what();

        // 回退到并发查询
        try {
            targets = ParseWithConcurrentQueries();
            parse_stats_.strategy_used = "concurrent";
        } catch (const std::exception& e2) {
            LOG_ERROR("Concurrent query also failed: " + std::string(e2.what()));
            parse_stats_.parse_errors++;
            parse_failed = true;
            failure_message = std::string("comprehensive query failed: ") + e.what() +
                              "; concurrent query failed: " + e2.what();
        }
    }

    FilterTargets(targets);
    parse_stats_.targets_parsed = targets.size();

    const auto end_time = std::chrono::high_resolution_clock::now();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    parse_stats_.parse_time_ms = elapsed_ms;

    const bool had_errors = parse_stats_.parse_errors > errors_before;
    if (parse_failed || (targets.empty() && had_errors)) {
        if (failure_message.empty()) {
            failure_message = "Bazel queries reported parse errors and produced no targets";
        }
        LOG_ERROR("Workspace parsing failed: " + failure_message);
        throw std::runtime_error("Failed to parse Bazel workspace: " + failure_message);
    }

    {
        std::lock_guard<std::mutex> lock(GetParsedWorkspaceCacheMutex());
        GetParsedWorkspaceCache()[cache_key] =
            ParsedWorkspaceCacheEntry{
                std::make_shared<std::unordered_map<std::string, BazelTarget>>(std::move(targets)),
                fingerprint};
    }

    // Return from the cache to avoid use-after-move
    std::lock_guard<std::mutex> lock(GetParsedWorkspaceCacheMutex());
    return *GetParsedWorkspaceCache()[cache_key].targets;
}

bool AdvancedBazelQueryParser::ValidateBazelEnvironment() {
    try {
        std::string version_output = ExecuteBazelCommand("--version");
        LOG_INFO("Bazel version: " + version_output);
        
        std::string workspace_info = ExecuteBazelCommand("info workspace");
        LOG_INFO("Workspace info: " + workspace_info);
        
        return true;
    } catch (const std::exception& e) {
        LOG_ERROR("Bazel environment validation failed: " + std::string(e.what()));
        return false;
    }
}

std::unordered_map<std::string, BazelTarget> AdvancedBazelQueryParser::ParseWithComprehensiveQuery() {
    std::unordered_map<std::string, BazelTarget> targets;

    std::string query_expr = "kind(\"cc_.* rule\", ";
    query_expr.reserve(128);
    query_expr += target_scope;
    query_expr += ")";
    std::string query = "query ";
    query += ShellQuote(query_expr);
    query += " --output=label_kind";
    query += query_etr_command;

    bool partial_success = false;
    std::string output = ExecuteBazelCommand(query, &partial_success);
    if (partial_success) {
        parse_stats_.parse_errors++;
        LOG_WARN("Comprehensive query returned partial results (Bazel exit code 3)");
    }

    if (output.empty()) {
        LOG_WARN("Comprehensive query returned empty output");
        return targets;
    }

    std::vector<std::string> lines = SplitLines(output);

    for (const auto& line : lines) {
        if (line.empty()) continue;

        BazelTarget target = ParseTargetFromLabelKind(line);
        if (target.empty()) {
            parse_stats_.parse_errors++;
            continue;
        }

        QueryTargetDetails(target);
        if (!target.empty()) {
            targets.emplace(target.full_label, std::move(target));
        }
    }

    parse_stats_.targets_parsed += targets.size();
    LOG_INFO("Comprehensive query found " + std::to_string(targets.size()) + " targets");
    return targets;
}

BazelTarget AdvancedBazelQueryParser::ParseTargetFromLabelKind(const std::string& line) {
    BazelTarget target;

    std::istringstream iss(line);
    std::string rule_type, rule_word, target_label;

    if (!(iss >> rule_type >> rule_word >> target_label)) {
        // Malformed line: return empty target instead of partial data
        LOG_WARN("Failed to parse label_kind line: " + line);
        return target;
    }

    target.rule_type = std::move(rule_type);

    // 解析目标标签
    size_t last_colon = target_label.find_last_of(':');
    if (last_colon != std::string::npos) {
        target.name = target_label.substr(last_colon + 1);
        std::string target_path = target_label.substr(0, last_colon);

        target.path = ConvertBazelLabelToPath(std::move(target_path));
    } else {
        target.path = ConvertBazelLabelToPath(target_label);
        target.name = target_label;
    }

    target.full_label = std::move(target_label);

    return target;
}

void AdvancedBazelQueryParser::QueryTargetDetails(BazelTarget& target) {
    try {
        std::string target_label = target.full_label.empty() ?
            target.path + target.name : target.full_label;
        try {
            std::string query_expr = "kind(\".* rule\", ";
            query_expr.reserve(256);
            query_expr += target_label;
            query_expr += ") union kind(\".* rule\", deps(";
            query_expr += target_label;
            query_expr += ", 1)) union labels(srcs, ";
            query_expr += target_label;
            query_expr += ") union labels(hdrs, ";
            query_expr += target_label;
            query_expr += ")";
            std::string unified_query = "query ";
            unified_query.reserve(256);
            unified_query += ShellQuote(query_expr);
            unified_query += " --output=label_kind";
            unified_query += query_etr_command;

            std::string unified_output = ExecuteBazelCommand(unified_query);
            std::vector<std::string> lines = SplitLines(unified_output);

            for (const auto& line : lines) {
                if (line.empty()) continue;

                std::istringstream iss(line);
                std::string kind_word;
                std::string type_word;
                std::string label;

                if (!(iss >> kind_word >> type_word >> label)) {
                    continue;
                }

                if (type_word == "rule") {
                    if (label == target_label) {
                        if (target.rule_type.empty()) {
                            target.rule_type = std::move(kind_word);
                        }
                        continue;
                    }

#ifndef CHECK_EXTERN_DEPS
                    if (!label.empty() && label.find("@") != 0) {
                        target.deps.emplace_back(std::move(label));
                    }
#endif // CHECK_EXTERN_DEPS
                    continue;
                }

                std::string file_path = ConvertBazelLabelToPath(label);
                if (file_path.empty()) {
                    continue;
                }

                auto lower_ext_pos = file_path.find_last_of('.');
                std::string ext = (lower_ext_pos != std::string::npos)
                                      ? file_path.substr(lower_ext_pos)
                                      : "";

                if (ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".hxx") {
                    target.hdrs.emplace_back(std::move(file_path));
                } else {
                    target.srcs.emplace_back(std::move(file_path));
                }
            }

            // 未拿到规则类型
            if (target.rule_type.empty()) {
                target.rule_type = "unknown";
            }

        } catch (const std::exception& e) {
            LOG_WARN("Failed to query unified details for " + target_label + ": " + std::string(e.what()));
            parse_stats_.parse_errors++;
        }

    } catch (const std::exception& e) {
        LOG_ERROR("Comprehensive query failed for " + target.full_label + ": " + std::string(e.what()));
        parse_stats_.parse_errors++;
    }
}

std::unordered_map<std::string, BazelTarget> AdvancedBazelQueryParser::ParseWithIndividualQueries() {
    std::unordered_map<std::string, BazelTarget> targets;
    parse_stats_.strategy_used = "individual";

    try {
        // 获取所有C++相关的目标，而不是所有目标，提高效率
        std::string query_expr = "kind(\"cc_.* rule\", ";
        query_expr.reserve(128);
        query_expr += target_scope;
        query_expr += ")";
        std::string query_cmd = "query ";
        query_cmd += ShellQuote(query_expr);
        query_cmd += " --output=label";
        query_cmd += query_etr_command;

        bool partial_success = false;
        std::string targets_output = ExecuteBazelCommand(query_cmd, &partial_success);
        if (partial_success) {
            parse_stats_.parse_errors++;
            LOG_WARN("Individual target query returned partial results (Bazel exit code 3)");
        }
        std::vector<std::string> target_labels = SplitLines(targets_output);

        LOG_INFO("Found " + std::to_string(target_labels.size()) + " C++ targets to query individually");

        for (const auto& label : target_labels) {
            try {
                // 创建基础目标对象
                BazelTarget target;
                target.full_label = label;

                // 解析路径和名称
                size_t last_colon = label.find_last_of(':');
                std::string target_path;
                if (last_colon != std::string::npos) {
                    target_path = label.substr(0, last_colon);
                    target.name = label.substr(last_colon + 1);
                } else {
                    target_path = label;
                    size_t last_slash = label.find_last_of('/');
                    target.name = (last_slash != std::string::npos) ? label.substr(last_slash + 1) : label;
                }

                target.path = ConvertBazelLabelToPath(std::move(target_path));

                // 查询目标详细信息
                QueryTargetDetails(target);

                if (!target.empty()) {
                    // 使用完整标签作为key，避免名称冲突
                    targets.emplace(target.full_label, std::move(target));
                }

                // 添加小延迟避免过多请求
                std::this_thread::sleep_for(std::chrono::milliseconds(10));

            } catch (const std::exception& e) {
                LOG_ERROR("Failed to query target " + label + ": " + std::string(e.what()));
                parse_stats_.parse_errors++;
                continue;
            }
        }

    } catch (const std::exception& e) {
        LOG_ERROR("Failed to get target list: " + std::string(e.what()));
        parse_stats_.parse_errors++;
        // 如果C++目标查询失败，回退到查询所有目标
        return ParseAllTargetsFallback();
    }

    parse_stats_.targets_parsed += targets.size();
    return targets;
}

std::unordered_map<std::string, BazelTarget> AdvancedBazelQueryParser::ParseWithConcurrentQueries() {
    std::unordered_map<std::string, BazelTarget> targets;
    parse_stats_.strategy_used = "concurrent";

    try {
        // 获取所有C++相关的目标
        std::string query_expr = "kind(\"cc_.* rule\", ";
        query_expr.reserve(128);
        query_expr += target_scope;
        query_expr += ")";
        std::string query_cmd = "query ";
        query_cmd += ShellQuote(query_expr);
        query_cmd += " --output=label";
        query_cmd += query_etr_command;

        bool partial_success = false;
        std::string targets_output = ExecuteBazelCommand(query_cmd, &partial_success);
        if (partial_success) {
            parse_stats_.parse_errors++;
            LOG_WARN("Concurrent query returned partial results (Bazel exit code 3)");
        }
        if (targets_output.empty()) {
            LOG_WARN("Concurrent query returned empty target list");
            return targets;
        }

        std::vector<std::string> target_labels = SplitLines(targets_output);

        LOG_INFO("Found " + std::to_string(target_labels.size()) + " C++ targets to query concurrently");

        // 使用并发处理目标
        QueryTargetDetailsBatch(target_labels, targets);

    } catch (const std::exception& e) {
        LOG_ERROR("Failed to get target list: " + std::string(e.what()));
        parse_stats_.parse_errors++;
        // 如果C++目标查询失败，回退到并发查询所有目标
        return ParseAllTargetsConcurrentFallback();
    }

    parse_stats_.targets_parsed += targets.size();
    return targets;
}

void AdvancedBazelQueryParser::QueryTargetDetailsBatch(const std::vector<std::string>& target_labels,
                                                      std::unordered_map<std::string, BazelTarget>& targets) {
    const size_t worker_count = std::max<size_t>(1, std::thread::hardware_concurrency());
    const size_t batch_size = std::max<size_t>(1, std::min(target_labels.size(), worker_count * 4));
    std::vector<std::future<std::vector<BazelTarget>>> futures;
    futures.reserve((target_labels.size() + batch_size - 1) / batch_size);

    // 分批处理目标
    for (size_t i = 0; i < target_labels.size(); i += batch_size) {
        size_t end = std::min(i + batch_size, target_labels.size());
        std::vector<std::string> batch(target_labels.begin() + i, target_labels.begin() + end);

        // 异步处理每个批次
        futures.emplace_back(std::async(std::launch::async, [this, batch = std::move(batch)]() {
            return ProcessTargetBatch(batch);
        }));
    }

    // 收集结果
    std::mutex targets_mutex;
    for (auto& future : futures) {
        try {
            auto batch_results = future.get();
            {
                std::lock_guard<std::mutex> lock(targets_mutex);
                for (auto& target : batch_results) {
                    if (!target.empty()) {
                        targets.emplace(target.full_label, std::move(target));
                    }
                }
            }
        } catch (const std::exception& e) {
            LOG_ERROR("Batch processing failed: " + std::string(e.what()));
            parse_stats_.parse_errors++;
        }
    }
}

std::vector<BazelTarget> AdvancedBazelQueryParser::ProcessTargetBatch(const std::vector<std::string>& batch_labels) {
    std::vector<BazelTarget> batch_results;
    batch_results.reserve(batch_labels.size());

    for (const auto& label : batch_labels) {
        try {
            auto target = ProcessSingleTarget(label);
            if (!target.empty()) {
                batch_results.emplace_back(std::move(target));
            }
        } catch (const std::exception& e) {
            LOG_ERROR("Failed to process target " + label + ": " + std::string(e.what()));
            parse_stats_.parse_errors++;
        }
    }

    return batch_results;
}

BazelTarget AdvancedBazelQueryParser::ProcessSingleTarget(const std::string& label) {
    BazelTarget target;
    target.full_label = label;

    // 解析路径和名称
    size_t last_colon = label.find_last_of(':');
    std::string target_path;
    if (last_colon != std::string::npos) {
        target_path = label.substr(0, last_colon);
        target.name = label.substr(last_colon + 1);
    } else {
        target_path = label;
        size_t last_slash = label.find_last_of('/');
        target.name = (last_slash != std::string::npos) ? label.substr(last_slash + 1) : label;
    }

    target.path = ConvertBazelLabelToPath(std::move(target_path));

    QueryTargetDetails(target);

    return target;
}

std::unordered_map<std::string, BazelTarget> AdvancedBazelQueryParser::ParseAllTargetsFallback() {
    std::unordered_map<std::string, BazelTarget> targets;

    std::string query_cmd;
    query_cmd.reserve(128);
    query_cmd += "query ";
    query_cmd += ShellQuote(target_scope);
    query_cmd += " --output=label";
    query_cmd += query_etr_command;

    bool partial_success = false;
    std::string targets_output = ExecuteBazelCommand(query_cmd, &partial_success);
    if (partial_success) {
        parse_stats_.parse_errors++;
        LOG_WARN("Fallback query returned partial results (Bazel exit code 3)");
    }
    std::vector<std::string> target_labels = SplitLines(targets_output);

    LOG_INFO("Fallback: Found " + std::to_string(target_labels.size()) + " total targets to query");

    int processed = 0;
    for (const auto& label : target_labels) {
        try {
            if (label.find("cc_") == std::string::npos) {
                continue;
            }

            BazelTarget target;
            target.full_label = label;

            size_t last_colon = label.find_last_of(':');
            std::string target_path;
            if (last_colon != std::string::npos) {
                target_path = label.substr(0, last_colon);
                target.name = label.substr(last_colon + 1);
            } else {
                target_path = label;
                target.name = label;
            }

            target.path = ConvertBazelLabelToPath(std::move(target_path));

            QueryTargetDetails(target);

            if (!target.empty()) {
                targets.emplace(target.full_label, std::move(target));
            }

            processed++;
            if (processed % 50 == 0) {
                LOG_INFO("Processed " + std::to_string(processed) + " targets");
            }

        } catch (const std::exception& e) {
            LOG_ERROR("Failed to query target " + label + ": " + std::string(e.what()));
            parse_stats_.parse_errors++;
            continue;
        }
    }

    return targets;
}

std::unordered_map<std::string, BazelTarget> AdvancedBazelQueryParser::ParseAllTargetsConcurrentFallback() {
    std::unordered_map<std::string, BazelTarget> targets;

    std::string query_cmd;
    query_cmd.reserve(128);
    query_cmd += "query ";
    query_cmd += ShellQuote(target_scope);
    query_cmd += " --output=label";
    query_cmd += query_etr_command;

    bool partial_success = false;
    std::string targets_output = ExecuteBazelCommand(query_cmd, &partial_success);
    if (partial_success) {
        parse_stats_.parse_errors++;
        LOG_WARN("Concurrent fallback query returned partial results (Bazel exit code 3)");
    }
    std::vector<std::string> target_labels = SplitLines(targets_output);

    LOG_INFO("Concurrent fallback: Found " + std::to_string(target_labels.size()) + " total targets to query");

    // 过滤只保留C++相关目标
    std::vector<std::string> cpp_targets;
    cpp_targets.reserve(target_labels.size());
    for (const auto& label : target_labels) {
        if (label.find("cc_") != std::string::npos) {
            cpp_targets.emplace_back(label);
        }
    }

    LOG_INFO("Filtered to " + std::to_string(cpp_targets.size()) + " C++ targets");

    // 使用并发处理
    QueryTargetDetailsBatch(cpp_targets, targets);

    return targets;
}

std::string AdvancedBazelQueryParser::ExecuteBazelCommand(const std::string& command,
                                                          bool* partial_success) {
    if (partial_success) {
        *partial_success = false;
    }

    std::string full_command;
    if (!workspace_path.empty()) {
        full_command.reserve(workspace_path.size() + bazel_binary.size() + command.size() + 16);
        full_command += "cd ";
        full_command += ShellQuote(workspace_path);
        full_command += " && ";
    } else {
        full_command.reserve(bazel_binary.size() + command.size() + 2);
    }
    full_command += ShellQuote(bazel_binary);
    full_command += ' ';
    full_command += command;
    LOG_DEBUG("Executing Bazel command: " + full_command);

    const bool is_query = IsQueryCommand(command);
    const int attempts = std::max(0, retry_count_) + 1;
    int last_exit_code = -1;
    for (int attempt = 1; attempt <= attempts; ++attempt) {
        const auto [output, exit_code] = PipeCommandExecutor::executeWithStatus(full_command);
        if (exit_code == 0) {
            return output;
        }
        if (is_query && exit_code == 3) {
            // Bazel query exit code 3 means partial success: some packages failed
            // to load, but valid labels have still been printed to stdout.
            if (partial_success) {
                *partial_success = true;
            }
            LOG_WARN("Bazel query partially succeeded with exit code 3, keeping partial output: " +
                     command);
            return output;
        }
        last_exit_code = exit_code;
        if (attempt < attempts) {
            LOG_WARN("Bazel command failed with exit code " + std::to_string(exit_code) +
                     " (attempt " + std::to_string(attempt) + "/" + std::to_string(attempts) +
                     "), retrying: " + command);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    throw std::runtime_error("Bazel command failed with exit code " +
                             std::to_string(last_exit_code) + ": " + command);
}

std::string AdvancedBazelQueryParser::ExtractRuleType(const std::string& kind_output) {
    std::vector<std::string> lines = SplitLines(kind_output);
    for (const auto& line : lines) {
        std::istringstream iss(line);
        std::string rule_type, rule_word, target_label;
        if (iss >> rule_type >> rule_word >> target_label) {
            if (rule_word == "rule") {
                return rule_type;
            }
        }
    }
    return "unknown";
}

std::vector<std::string> AdvancedBazelQueryParser::ExtractDependencies(const std::string& target_label, const std::string& deps_output) {
    std::vector<std::string> deps;

    // Handle empty deps output gracefully
    if (deps_output.empty()) {
        return deps;
    }

    std::vector<std::string> lines = SplitLines(deps_output);
    deps.reserve(lines.size());

    for (const auto& line : lines) {
        if (line.find(target_label) != std::string::npos) {
            continue;
        }
#ifndef CHECK_EXTERN_DEPS
        if (!line.empty()) {
            if (line.find("@") != 0) {
                deps.emplace_back(line);
            }
        }
#endif // CHECK_EXTERN_DEPS
    }

    return deps;
}

std::vector<std::string> AdvancedBazelQueryParser::SplitLines(const std::string& input) {
    std::vector<std::string> lines;
    if (input.empty()) {
        return lines;
    }

    // Estimate ~32 bytes per line for reserve
    lines.reserve(std::max<size_t>(1, input.size() / 32));

    std::istringstream iss(input);
    std::string line;

    while (std::getline(iss, line)) {
        // Skip bazel informational lines
        if (line.find("Loading:") != std::string::npos ||
            line.find("INFO:") != std::string::npos) {
            continue;
        }

        // Skip empty or whitespace-only lines
        if (line.empty()) {
            continue;
        }

        // Skip lines that contain only whitespace
        bool all_whitespace = true;
        for (char c : line) {
            if (!std::isspace(static_cast<unsigned char>(c))) {
                all_whitespace = false;
                break;
            }
        }
        if (all_whitespace) {
            continue;
        }

        lines.emplace_back(std::move(line));
    }

    return lines;
}

std::string AdvancedBazelQueryParser::ConvertBazelLabelToPath(const std::string& bazel_label) {
    if (bazel_label.empty()) {
        return "";
    }

    if (bazel_label.find("//") != 0) {
        return bazel_label;
    }

    // 移除开头的"//"
    std::string label = bazel_label.substr(2);
    std::string package_path;
    std::string target_name;

    // 查找冒号分隔符
    size_t colon_pos = label.find(':');

    if (colon_pos != std::string::npos) {
        package_path = label.substr(0, colon_pos);
        target_name = label.substr(colon_pos + 1);
    } else {
        package_path = std::move(label);
        size_t last_slash = package_path.find_last_of('/');
        if (last_slash != std::string::npos) {
            target_name = package_path.substr(last_slash + 1);
        } else {
            target_name = package_path;
        }
    }

    // 处理根包情况
    if (package_path.empty()) {
        package_path = ".";
    }

    // 构建完整路径
    fs::path full_path;

    if (target_name.empty()) {
        full_path = fs::path(workspace_path) / package_path;
    } else {
        full_path = fs::path(workspace_path) / package_path / target_name;
    }

    return full_path.string();
}
