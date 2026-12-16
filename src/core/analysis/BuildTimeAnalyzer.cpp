#include "BuildTimeAnalyzer.h"
#include "common/ShellQuote.h"
#include "pipe.h"
#include "log/logger.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <queue>
#include <stack>
#include <regex>
#include <unordered_set>
#include <cmath>
#include <ctime>
#include <sys/resource.h>
#include <unistd.h>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace bazel_analyzer {

// 静态常量定义
const std::string BuildTimeAnalyzer::DEFAULT_PROFILE_OPTIONS =
    "--profile=profile_detailed.json "
    "--record_full_profiler_data "
    "--noexperimental_inmemory_dotd_files "
    "--noexperimental_inmemory_jdeps_files "
    "--noshow_progress "
    "--noshow_loading_progress "
    "--color=no";

const std::string BuildTimeAnalyzer::DEFAULT_PROFILE_FILE = "profile_detailed.json";

// 私有实现类
class BuildTimeAnalyzer::Impl {
private:
    // 核心数据
    std::vector<std::shared_ptr<BuildEvent>> events_;
    std::vector<CriticalPathNode> critical_path_;
    std::vector<OptimizationSuggestion> suggestions_;
    std::vector<TargetStats> target_stats_;
    BuildPhaseStats stats_;
    std::chrono::microseconds total_build_time_{0};
    std::chrono::microseconds total_analysis_time_{0};
    std::chrono::microseconds profile_generation_time_{0};

    // 配置参数
    std::string workspace_path_;
    std::string bazel_binary_;
    std::vector<std::string> build_targets_;
    std::string profile_options_;
    std::string profile_path_;
    std::string export_directory_;
    size_t max_critical_path_length_{10};
    double analysis_threshold_seconds_{1.0};

    // 内部数据结构
    std::unordered_map<std::string, std::vector<std::shared_ptr<BuildEvent>>> events_by_thread_;
    std::unordered_map<std::string, std::chrono::microseconds> rule_type_times_;
    std::unordered_map<std::string, std::chrono::microseconds> target_times_;
    std::unordered_map<std::string, std::shared_ptr<BuildEvent>> event_by_id_;
    std::unordered_map<std::string, std::vector<std::string>> dependencies_;
    std::unordered_map<std::string, std::vector<std::string>> dependents_;

    // 分析结果
    AnalysisResult analysis_result_;

    // 解析统计
    ParseStatistics parse_statistics_;

    // 分析状态
    bool is_analyzed_{false};
    bool has_profile_{false};
    mutable std::string last_error_;

    // 线程安全
    mutable std::mutex analysis_mutex_;

public:
    Impl(const std::string& workspace_path, const std::string& bazel_binary)
        : workspace_path_(workspace_path),
          bazel_binary_(bazel_binary),
          profile_options_(BuildTimeAnalyzer::DEFAULT_PROFILE_OPTIONS),
          profile_path_(BuildTimeAnalyzer::DEFAULT_PROFILE_FILE),
          export_directory_("bazel_analysis_reports") {

        build_targets_.push_back("//...");

        if (!workspace_path_.empty() && workspace_path_ != ".") {
            try {
                workspace_path_ = fs::absolute(workspace_path_).string();
            } catch (const std::exception&) {
                // 保持原样
            }
        }
    }

    ~Impl() {
        ClearAnalysis();
    }

    void SetWorkspacePath(const std::string& workspace_path) {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        workspace_path_ = workspace_path;
        if (!workspace_path_.empty() && workspace_path_ != ".") {
            try {
                workspace_path_ = fs::absolute(workspace_path_).string();
            } catch (const std::exception&) {
            }
        }
    }

    void SetBazelBinary(const std::string& bazel_binary) {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        bazel_binary_ = bazel_binary;
    }

    void SetBuildTargets(const std::vector<std::string>& targets) {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        build_targets_ = targets;
        if (build_targets_.empty()) {
            build_targets_.emplace_back("//...");
        }
    }

    [[nodiscard]] AnalysisResult RunFullAnalysis(const std::vector<std::string>& targets,
                                  bool force_regenerate) {
        std::lock_guard<std::mutex> lock(analysis_mutex_);

        analysis_result_ = AnalysisResult();

        std::vector<std::string> old_targets = build_targets_;

        try {
            if (!targets.empty()) {
                build_targets_ = targets;
            }

            auto total_start = std::chrono::high_resolution_clock::now();

            if (!EnsureProfileExists(force_regenerate)) {
                analysis_result_.success = false;
                analysis_result_.error_message = "Failed to ensure profile exists: " + last_error_;
                build_targets_ = std::move(old_targets);
                return analysis_result_;
            }

            auto after_generation = std::chrono::high_resolution_clock::now();
            analysis_result_.generation_time = std::chrono::duration_cast<std::chrono::microseconds>(
                after_generation - total_start);

            if (!LoadAndAnalyze(false)) {
                analysis_result_.success = false;
                analysis_result_.error_message = "Failed to load and analyze profile: " + last_error_;
                build_targets_ = std::move(old_targets);
                return analysis_result_;
            }

            auto after_analysis = std::chrono::high_resolution_clock::now();
            analysis_result_.analysis_time = std::chrono::duration_cast<std::chrono::microseconds>(
                after_analysis - after_generation);

            analysis_result_.stats = stats_;
            analysis_result_.suggestions = std::move(suggestions_);
            analysis_result_.critical_paths = std::move(critical_path_);

            ExportReports();

            analysis_result_.success = true;

            build_targets_ = std::move(old_targets);

            return analysis_result_;

        } catch (const std::exception& e) {
            analysis_result_.success = false;
            analysis_result_.error_message = "Exception during full analysis: " + std::string(e.what());
            build_targets_ = std::move(old_targets);
            return analysis_result_;
        }
    }

    [[nodiscard]] std::vector<CriticalPathNode> GetCriticalPath() const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return critical_path_;
    }

    [[nodiscard]] std::vector<OptimizationSuggestion> GetOptimizationSuggestions() const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return suggestions_;
    }

    [[nodiscard]] BuildPhaseStats GetBuildStats() const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return stats_;
    }

    [[nodiscard]] ParseStatistics GetParseStatistics() const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return parse_statistics_;
    }

    // Feature #1: Build profile comparison
    [[nodiscard]] ProfileComparison CompareProfiles(const std::string& old_profile_path,
                                                     const std::string& new_profile_path) const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return DoCompareProfiles(old_profile_path, new_profile_path);
    }

    // Feature #2: Per-target build time breakdown
    [[nodiscard]] std::vector<TargetBuildBreakdown> GetTargetBreakdown(size_t top_n = 20) const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return DoGetTargetBreakdown(top_n);
    }

    // Feature #4: Build time trend tracking
    [[nodiscard]] BuildTimeTrend GetBuildTimeTrend(
            const std::string& history_dir = ".bazel-analyzer/history") const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return DoGetBuildTimeTrend(history_dir);
    }

    // Feature #5: Critical path visualization JSON
    [[nodiscard]] std::string GenerateCriticalPathJson() const {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        return DoGenerateCriticalPathJson();
    }

    void ClearAnalysis() {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        ClearAnalysisLocked();
    }

private:
    // 调用方必须已持有 analysis_mutex_
    void ClearAnalysisLocked() {
        events_.clear();
        critical_path_.clear();
        suggestions_.clear();
        target_stats_.clear();
        events_by_thread_.clear();
        rule_type_times_.clear();
        target_times_.clear();
        event_by_id_.clear();
        dependencies_.clear();
        dependents_.clear();

        stats_ = BuildPhaseStats{};
        total_build_time_ = std::chrono::microseconds{0};
        total_analysis_time_ = std::chrono::microseconds{0};
        profile_generation_time_ = std::chrono::microseconds{0};

        analysis_result_ = AnalysisResult{};
        parse_statistics_ = ParseStatistics{};
        is_analyzed_ = false;
        last_error_.clear();
    }

    [[nodiscard]] bool ValidateWorkspace() const {
        if (workspace_path_.empty()) {
            last_error_ = "Workspace path is empty";
            return false;
        }

        try {
            if (!fs::exists(workspace_path_)) {
                last_error_ = "Workspace path does not exist: " + workspace_path_;
                return false;
            }

            if (!fs::is_directory(workspace_path_)) {
                last_error_ = "Workspace path is not a directory: " + workspace_path_;
                return false;
            }

            return true;
        } catch (const std::exception& e) {
            last_error_ = "Error validating workspace: " + std::string(e.what());
            return false;
        }
    }

    [[nodiscard]] bool ValidateBazelBinary() const {
        if (bazel_binary_.empty()) {
            last_error_ = "Bazel binary path is empty";
            return false;
        }

        try {
            std::string test_command;
            if (workspace_path_ != "." && !workspace_path_.empty()) {
                test_command = "cd " + ShellQuote(workspace_path_) + " && " +
                               ShellQuote(bazel_binary_) + " version";
            } else {
                test_command = ShellQuote(bazel_binary_) + " version";
            }

            auto [output, exit_code] = PipeCommandExecutor::executeWithStatus(
                PipeCommandExecutor::setCommand(test_command));

            if (exit_code != 0) {
                last_error_ = "Bazel binary is not executable or not found: " + bazel_binary_;
                return false;
            }

            return true;
        } catch (const std::exception& e) {
            last_error_ = "Error validating bazel binary: " + std::string(e.what());
            return false;
        }
    }

    [[nodiscard]] bool ValidateConfiguration() const {
        if (!ValidateWorkspace()) {
            return false;
        }

        if (!ValidateBazelBinary()) {
            return false;
        }

        if (build_targets_.empty()) {
            last_error_ = "No build targets specified";
            return false;
        }

        return true;
    }

    [[nodiscard]] std::pair<std::string, int> ExecuteBazelCommand(const std::string& command) const {
        std::string full_command;

        if (workspace_path_ != "." && !workspace_path_.empty()) {
            full_command = "cd " + ShellQuote(workspace_path_) + " && " + command;
        } else {
            full_command = command;
        }

        return PipeCommandExecutor::executeWithStatus(
            PipeCommandExecutor::setCommand(full_command));
    }

    [[nodiscard]] std::string BuildFullBazelCommand(const std::vector<std::string>& targets,
                                     const std::string& additional_args = "") const {
        std::stringstream cmd;

        cmd << ShellQuote(bazel_binary_) << " build";

        const auto& actual_targets = targets.empty() ? build_targets_ : targets;
        for (const auto& target : actual_targets) {
            cmd << " " << ShellQuote(target);
        }

        std::string profile_options = profile_options_;
        if (workspace_path_ != "." && !workspace_path_.empty()) {
            if (!fs::path(profile_path_).is_absolute()) {
                std::string absolute_profile_path = fs::absolute(fs::path(workspace_path_) / profile_path_).string();
                size_t pos = profile_options.find("--profile=");
                if (pos != std::string::npos) {
                    size_t end = profile_options.find(' ', pos);
                    if (end == std::string::npos) end = profile_options.length();
                    profile_options = profile_options.substr(0, pos) +
                                     "--profile=" + ShellQuote(absolute_profile_path) +
                                     profile_options.substr(end);
                }
            }
        }

        cmd << " " << profile_options;

        if (!additional_args.empty()) {
            cmd << " " << additional_args;
        }

        return cmd.str();
    }

    bool EnsureProfileExists(bool force_regenerate = false) {
        if (!ValidateConfiguration()) {
            return false;
        }

        if (force_regenerate) {
            CleanProfileFile();
        }

        if (ProfileFileExists() && ValidateProfileFile()) {
            has_profile_ = true;
            return true;
        }

        has_profile_ = GenerateProfile();
        return has_profile_;
    }

    [[nodiscard]] bool ProfileFileExists() const {
        try {
            std::string actual_profile_path = profile_path_;

            if (!fs::path(actual_profile_path).is_absolute() &&
                workspace_path_ != "." && !workspace_path_.empty()) {
                actual_profile_path = fs::path(workspace_path_) / profile_path_;
            }

            return fs::exists(actual_profile_path) && fs::file_size(actual_profile_path) > 0;
        } catch (const std::exception&) {
            return false;
        }
    }

    [[nodiscard]] bool ValidateProfileFile() const {
        std::string actual_profile_path = profile_path_;

        if (!fs::path(actual_profile_path).is_absolute() &&
            workspace_path_ != "." && !workspace_path_.empty()) {
            actual_profile_path = fs::path(workspace_path_) / profile_path_;
        }

        if (!ProfileFileExists()) {
            last_error_ = "Profile file does not exist: " + actual_profile_path;
            return false;
        }

        try {
            std::ifstream file(actual_profile_path);
            if (!file.is_open()) {
                last_error_ = "Failed to open profile file: " + actual_profile_path;
                return false;
            }

            json profile_data = json::parse(file);
            bool has_trace_events = profile_data.contains("traceEvents");
            bool has_other_data = profile_data.contains("otherData") ||
                                 profile_data.contains("displayTimeUnit") ||
                                 !profile_data.empty();

            file.close();

            if (!has_trace_events && !has_other_data) {
                last_error_ = "Profile file does not contain required fields";
                return false;
            }

            return true;
        } catch (const std::exception& e) {
            last_error_ = "JSON parsing error: " + std::string(e.what());
            return false;
        }
    }

    bool CleanProfileFile() const {
        try {
            std::string actual_profile_path = profile_path_;
            if (!fs::path(actual_profile_path).is_absolute() &&
                workspace_path_ != "." && !workspace_path_.empty()) {
                actual_profile_path = fs::path(workspace_path_) / profile_path_;
            }

            if (fs::exists(actual_profile_path)) {
                fs::remove(actual_profile_path);
                return true;
            }
            return false;
        } catch (const std::exception& e) {
            last_error_ = "Failed to clean profile file: " + std::string(e.what());
            return false;
        }
    }

    bool GenerateProfile(const std::vector<std::string>& targets = {},
                        const std::string& additional_args = "") {
        if (!ValidateConfiguration()) {
            return false;
        }

        try {
            std::string full_command = BuildFullBazelCommand(targets, additional_args);

            auto start_time = std::chrono::high_resolution_clock::now();

            auto [output, exit_code] = ExecuteBazelCommand(full_command);

            auto end_time = std::chrono::high_resolution_clock::now();
            profile_generation_time_ = std::chrono::duration_cast<std::chrono::microseconds>(
                end_time - start_time);

            ParseGenerationOutput(output, exit_code);

            if (exit_code != 0) {
                last_error_ = "Bazel command failed with exit code: " + std::to_string(exit_code);
                return false;
            }

            if (!ValidateProfileFile()) {
                last_error_ = "Generated profile file is invalid";
                return false;
            }

            has_profile_ = true;
            return true;

        } catch (const std::exception& e) {
            last_error_ = "Exception during profile generation: " + std::string(e.what());
            return false;
        }
    }

    void ParseGenerationOutput(const std::string& output, [[maybe_unused]] int exit_code) {
        // 简单解析输出，获取基本信息
        std::regex action_count_regex(R"((\d+)\s+action(s?)\s+completed)");
        std::smatch matches;

        if (std::regex_search(output, matches, action_count_regex)) {
            if (matches.size() >= 2) {
                // 记录操作数量
            }
        }
    }

    bool LoadAndAnalyze(bool auto_generate_if_missing = true) {
        // 调用方（RunFullAnalysis）已持有 analysis_mutex_
        ClearAnalysisLocked();

        if (!LoadProfile(auto_generate_if_missing)) {
            return false;
        }

        is_analyzed_ = true;
        return true;
    }

    bool LoadProfile(bool auto_generate_if_missing = true) {
        std::string actual_profile_path = profile_path_;
        if (!fs::path(actual_profile_path).is_absolute() &&
            workspace_path_ != "." && !workspace_path_.empty()) {
            actual_profile_path = fs::path(workspace_path_) / profile_path_;
        }

        if (!ProfileFileExists()) {
            if (auto_generate_if_missing) {
                if (!GenerateProfile()) {
                    return false;
                }
            } else {
                last_error_ = "Profile file not found: " + actual_profile_path;
                return false;
            }
        }

        if (!ValidateProfileFile()) {
            if (auto_generate_if_missing) {
                if (!GenerateProfile()) {
                    return false;
                }
            } else {
                return false;
            }
        }

        std::ifstream file(actual_profile_path);
        if (!file.is_open()) {
            last_error_ = "Failed to open profile file: " + actual_profile_path;
            return false;
        }

        auto analysis_start = std::chrono::high_resolution_clock::now();

        try {
            std::stringstream buffer;
            buffer << file.rdbuf();
            std::string json_content = std::move(buffer).str();
            file.close();

            if (!ParseProfileData(json_content)) {
                return false;
            }

            BuildDependencyGraph();

            CalculateCriticalPath();
            AnalyzeConcurrency();
            AnalyzeCacheEfficiency();
            AnalyzeMemoryUsage();
            AnalyzeVFSOperations();
            CalculateTargetStatistics();
            GenerateOptimizationSuggestions();

            auto analysis_end = std::chrono::high_resolution_clock::now();
            total_analysis_time_ = std::chrono::duration_cast<std::chrono::microseconds>(
                analysis_end - analysis_start);

            // 记录解析统计
            parse_statistics_.elapsed_ms =
                std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(
                    analysis_end - analysis_start).count();
            parse_statistics_.targets_analyzed = target_times_.size();

            return true;
        } catch (const std::exception& e) {
            last_error_ = "Exception during profile loading: " + std::string(e.what());
            return false;
        }
    }

    bool ParseProfileData(const std::string& json_content) {
        try {
            json profile_data = json::parse(json_content);

            if (!profile_data.contains("traceEvents")) {
                last_error_ = "Profile file does not contain traceEvents";
                return false;
            }

            const auto& trace_events = profile_data["traceEvents"];
            size_t event_count = trace_events.size();
            events_.reserve(event_count);

            for (const auto& event : trace_events) {
                // 检查必需字段
                if (!event.contains("name") || !event.contains("ts") ||
                    !event.contains("dur")) {
                    parse_statistics_.parse_errors++;
                    continue;
                }

                // 安全提取字符串值 - 带错误恢复
                std::string name;
                try {
                    name = event["name"].get<std::string>();
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse event name: ") + e.what());
                    continue;
                }

                std::string cat;
                try {
                    cat = event.value("cat", "OTHER");
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse event category: ") + e.what());
                    cat = "OTHER";
                }

                std::string tid;
                try {
                    tid = event.value("tid", "0");
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse thread id: ") + e.what());
                    tid = "0";
                }

                std::string pid;
                try {
                    pid = event.value("pid", "0");
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse process id: ") + e.what());
                    pid = "0";
                }

                std::string event_id = pid + ":" + tid + ":" + name;

                // 安全提取时间值
                std::chrono::microseconds start{0};
                try {
                    start = std::chrono::microseconds(event["ts"].get<uint64_t>());
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse event timestamp for '") + name + "': " + e.what());
                    continue;
                }

                std::chrono::microseconds duration{0};
                try {
                    duration = std::chrono::microseconds(event["dur"].get<uint64_t>());
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse event duration for '") + name + "': " + e.what());
                    continue;
                }

                if (duration.count() / 1000000.0 < analysis_threshold_seconds_) {
                    continue;
                }

                EventType type = ClassifyEvent(name, cat);

                auto build_event = std::make_shared<BuildEvent>(std::move(name), type, start, duration);
                build_event->category = std::move(cat);
                build_event->thread_id = std::move(tid);

                // 安全提取 args
                try {
                    if (event.contains("args")) {
                        const auto& args = event["args"];
                        if (args.contains("outputs")) {
                            try {
                                build_event->output = args["outputs"].dump();
                            } catch (const std::exception& e) {
                                parse_statistics_.parse_errors++;
                                LOG_WARN(std::string("Failed to parse outputs: ") + e.what());
                            }
                        }

                        if (args.contains("inputs") && args["inputs"].is_array()) {
                            try {
                                for (const auto& input : args["inputs"]) {
                                    if (input.is_string()) {
                                        build_event->dependencies.emplace_back(input.get<std::string>());
                                    }
                                }
                            } catch (const std::exception& e) {
                                parse_statistics_.parse_errors++;
                                LOG_WARN(std::string("Failed to parse inputs: ") + e.what());
                            }
                        }
                    }
                } catch (const std::exception& e) {
                    parse_statistics_.parse_errors++;
                    LOG_WARN(std::string("Failed to parse args block: ") + e.what());
                }

                build_event->rule = ExtractRuleName(build_event->name);

                events_.emplace_back(std::move(build_event));
                const auto& stored_event = events_.back();
                events_by_thread_[stored_event->thread_id].emplace_back(stored_event);
                event_by_id_[event_id] = stored_event;

                if (!stored_event->rule.empty()) {
                    rule_type_times_[stored_event->rule] += duration;
                }

                std::string target = ExtractTargetName(stored_event->name);
                if (!target.empty()) {
                    target_times_[std::move(target)] += duration;
                }

                parse_statistics_.total_events_parsed++;

                stats_.total_duration += duration;
                switch (type) {
                    case EventType::PACKAGE_LOAD:
                        stats_.loading_duration += duration;
                        if (duration > stats_.longest_loading_time) {
                            stats_.longest_loading_time = duration;
                            stats_.longest_loading_event = stored_event->name;
                        }
                        break;
                    case EventType::ANALYSIS:
                        stats_.analysis_duration += duration;
                        if (duration > stats_.longest_analysis_time) {
                            stats_.longest_analysis_time = duration;
                            stats_.longest_analysis_event = stored_event->name;
                        }
                        break;
                    case EventType::EXECUTION:
                    case EventType::ACTION:
                        stats_.execution_duration += duration;
                        if (duration > stats_.longest_execution_time) {
                            stats_.longest_execution_time = duration;
                            stats_.longest_execution_event = stored_event->name;
                        }
                        break;
                    case EventType::VFS:
                        stats_.vfs_duration += duration;
                        stats_.total_vfs_operations++;
                        if (stored_event->name.find("read") != std::string::npos) {
                            stats_.vfs_read_operations++;
                        } else if (stored_event->name.find("write") != std::string::npos) {
                            stats_.vfs_write_operations++;
                        }
                        break;
                    default:
                        stats_.other_duration += duration;
                        break;
                }
            }

            if (!events_.empty()) {
                auto min_iter = std::min_element(events_.begin(), events_.end(),
                    [](const auto& a, const auto& b) {
                        return a->start_time < b->start_time;
                    });
                auto min_time = (*min_iter)->start_time;

                auto max_iter = std::max_element(events_.begin(), events_.end(),
                    [](const auto& a, const auto& b) {
                        return a->start_time + a->duration < b->start_time + b->duration;
                    });

                total_build_time_ = ((*max_iter)->start_time + (*max_iter)->duration) - min_time;

                for (auto& ev : events_) {
                    ev->percentage_of_total = (ev->duration.count() / 1000000.0) /
                                                (total_build_time_.count() / 1000000.0) * 100.0;
                }
            }

            return true;
        } catch (const std::exception& e) {
            last_error_ = "JSON parsing error: " + std::string(e.what());
            parse_statistics_.parse_errors++;
            return false;
        }
    }

    [[nodiscard]] EventType ClassifyEvent(std::string_view name, std::string_view category) const {
        std::string lower_name;
        lower_name.reserve(name.size());
        std::transform(name.begin(), name.end(), std::back_inserter(lower_name),
                       [](unsigned char c) { return std::tolower(c); });

        std::string lower_cat;
        lower_cat.reserve(category.size());
        std::transform(category.begin(), category.end(), std::back_inserter(lower_cat),
                       [](unsigned char c) { return std::tolower(c); });

        if (lower_name.find("action") != std::string::npos ||
            lower_name.find("exec") != std::string::npos ||
            lower_cat.find("action") != std::string::npos) {
            return EventType::ACTION;
        }
        else if (lower_name.find("package") != std::string::npos ||
                 lower_name.find("load") != std::string::npos ||
                 lower_name.find("starlark") != std::string::npos) {
            return EventType::PACKAGE_LOAD;
        }
        else if (lower_name.find("analyze") != std::string::npos ||
                 lower_name.find("analysis") != std::string::npos ||
                 lower_name.find("configure") != std::string::npos) {
            return EventType::ANALYSIS;
        }
        else if (lower_name.find("vfs") != std::string::npos ||
                 lower_name.find("file") != std::string::npos ||
                 lower_name.find("stat") != std::string::npos ||
                 lower_name.find("read") != std::string::npos ||
                 lower_name.find("write") != std::string::npos) {
            return EventType::VFS;
        }
        else if (lower_cat.find("execution") != std::string::npos ||
                 lower_name.find("spawn") != std::string::npos ||
                 lower_name.find("worker") != std::string::npos) {
            return EventType::EXECUTION;
        }

        return EventType::OTHER;
    }

    [[nodiscard]] std::string ExtractRuleName(std::string_view event_name) const {
        std::vector<std::string_view> rule_patterns = {
            "cc_", "java_", "py_", "go_", "rust_", "proto_", "genrule",
            "sh_", "test_", "binary_", "library_", "compiler_", "link_"
        };

        for (const auto& pattern : rule_patterns) {
            size_t pos = event_name.find(pattern);
            if (pos != std::string_view::npos) {
                size_t end = event_name.find(' ', pos);
                if (end != std::string_view::npos) {
                    return std::string(event_name.substr(pos, end - pos));
                }
                return std::string(event_name.substr(pos));
            }
        }

        std::regex rule_regex(R"((\w+_[\w_]+)\s+)");
        std::match_results<std::string_view::const_iterator> matches;

        if (std::regex_search(event_name.begin(), event_name.end(), matches, rule_regex)) {
            if (matches.size() >= 2) {
                return matches[1].str();
            }
        }

        return "";
    }

    [[nodiscard]] std::string ExtractTargetName(std::string_view event_name) const {
        std::regex target_regex(R"((//[^:\s]+:[^\s]+))");
        std::match_results<std::string_view::const_iterator> matches;

        if (std::regex_search(event_name.begin(), event_name.end(), matches, target_regex)) {
            if (matches.size() >= 2) {
                return matches[1].str();
            }
        }

        size_t colon_pos = event_name.find_last_of(':');
        if (colon_pos != std::string_view::npos && colon_pos > 0) {
            size_t start = event_name.rfind(' ', colon_pos);
            if (start != std::string_view::npos) {
                return std::string(event_name.substr(start + 1, colon_pos - start));
            }
            return std::string(event_name.substr(0, colon_pos));
        }

        return "";
    }

    void BuildDependencyGraph() {
        for (const auto& event : events_) {
            std::string event_id = "0:" + event->thread_id + ":" + event->name;

            for (const auto& dep : event->dependencies) {
                dependencies_[event_id].emplace_back(dep);
                dependents_[dep].emplace_back(event_id);
            }
        }
    }

    void CalculateCriticalPath() {
        critical_path_.clear();

        std::vector<std::string> root_nodes;
        for (const auto& event_pair : event_by_id_) {
            const auto& event_id = event_pair.first;
            if (dependencies_.find(event_id) == dependencies_.end() ||
                dependencies_[event_id].empty()) {
                root_nodes.emplace_back(event_id);
            }
        }

        for (const auto& root_node : root_nodes) {
            std::vector<std::string> current_path;
            std::chrono::microseconds current_duration{0};

            std::string current_node = root_node;
            while (event_by_id_.find(current_node) != event_by_id_.end()) {
                const auto& event = event_by_id_[current_node];
                current_path.emplace_back(event->name);
                current_duration += event->duration;

                if (dependents_.find(current_node) == dependents_.end() ||
                    dependents_[current_node].empty()) {
                    break;
                }

                std::string next_node;
                std::chrono::microseconds max_duration{0};
                for (const auto& dependent_id : dependents_[current_node]) {
                    if (event_by_id_.find(dependent_id) != event_by_id_.end()) {
                        const auto& dep_event = event_by_id_[dependent_id];
                        if (dep_event->duration > max_duration) {
                            max_duration = dep_event->duration;
                            next_node = dependent_id;
                        }
                    }
                }

                if (next_node.empty()) break;
                current_node = std::move(next_node);
            }

            if (!current_path.empty()) {
                CriticalPathNode path_node;
                path_node.event_name = std::move(current_path.back());
                path_node.cumulative_duration = current_duration;
                path_node.path = std::move(current_path);
                path_node.rule_type = event_by_id_[root_node]->rule;
                critical_path_.emplace_back(std::move(path_node));
            }
        }

        std::sort(critical_path_.begin(), critical_path_.end());

        if (critical_path_.size() > max_critical_path_length_) {
            critical_path_.resize(max_critical_path_length_);
        }
    }

    void AnalyzeConcurrency() {
        struct TimelineEvent {
            std::chrono::microseconds time;
            bool is_start;
            const BuildEvent* event;
        };

        std::vector<TimelineEvent> timeline;
        timeline.reserve(events_.size() * 2);
        for (const auto& event : events_) {
            if (event->type == EventType::ACTION || event->type == EventType::EXECUTION) {
                timeline.push_back({event->start_time, true, event.get()});
                timeline.push_back({event->start_time + event->duration, false, event.get()});
            }
        }

        std::sort(timeline.begin(), timeline.end(),
            [](const auto& a, const auto& b) {
                return a.time < b.time;
            });

        size_t current_concurrency = 0;
        std::chrono::microseconds last_time{0};
        std::chrono::microseconds total_weighted_concurrency{0};

        stats_.max_concurrent_actions = 0;

        for (const auto& tl_event : timeline) {
            if (last_time.count() > 0) {
                auto dur = tl_event.time - last_time;
                total_weighted_concurrency += dur * current_concurrency;
            }

            if (tl_event.is_start) {
                current_concurrency++;
                stats_.max_concurrent_actions = std::max(stats_.max_concurrent_actions, current_concurrency);
            } else {
                current_concurrency--;
            }

            last_time = tl_event.time;
        }

        if (total_build_time_.count() > 0) {
            stats_.average_concurrency = total_weighted_concurrency / total_build_time_;
        }
    }

    void AnalyzeCacheEfficiency() {
        size_t hits = 0;
        size_t misses = 0;

        for (const auto& event : events_) {
            if (IsCacheEvent(event->name)) {
                if (event->name.find("cache hit") != std::string::npos ||
                    event->name.find("remote cache hit") != std::string::npos ||
                    event->name.find("disk cache hit") != std::string::npos) {
                    hits++;
                } else if (event->name.find("cache miss") != std::string::npos ||
                           event->name.find("no cache") != std::string::npos ||
                           event->name.find("local execution") != std::string::npos) {
                    misses++;
                }
            }
        }

        stats_.cache_hits = hits;
        stats_.cache_misses = misses;

        if (hits + misses > 0) {
            stats_.cache_hit_rate = static_cast<double>(hits) / (hits + misses) * 100.0;
        }
    }

    [[nodiscard]] bool IsCacheEvent(std::string_view event_name) const {
        std::string lower_name;
        lower_name.reserve(event_name.size());
        std::transform(event_name.begin(), event_name.end(), std::back_inserter(lower_name),
                       [](unsigned char c) { return std::tolower(c); });

        return lower_name.find("cache") != std::string::npos ||
               lower_name.find("remote") != std::string::npos ||
               lower_name.find("disk") != std::string::npos ||
               lower_name.find("hit") != std::string::npos ||
               lower_name.find("miss") != std::string::npos;
    }

    void AnalyzeMemoryUsage() {
        size_t peak_memory = 0;
        size_t total_memory = 0;
        size_t memory_samples = 0;

        for (const auto& event : events_) {
            if (IsMemoryEvent(event->name)) {
                std::regex memory_regex(R"((\d+)\s*(kb|mb|gb))");
                std::smatch matches;
                std::string name_lower = event->name;
                std::transform(name_lower.begin(), name_lower.end(), name_lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

                if (std::regex_search(name_lower, matches, memory_regex)) {
                    if (matches.size() >= 3) {
                        size_t memory_value = 0;
                        try {
                            memory_value = std::stoull(matches[1]);
                        } catch (const std::exception&) {
                            continue;
                        }
                        std::string unit = matches[2];

                        if (unit == "mb") {
                            memory_value *= 1024;
                        } else if (unit == "gb") {
                            memory_value *= 1024 * 1024;
                        }

                        peak_memory = std::max(peak_memory, memory_value);
                        total_memory += memory_value;
                        memory_samples++;
                    }
                }
            }
        }

        stats_.peak_memory_usage = peak_memory;
        if (memory_samples > 0) {
            stats_.average_memory_usage = total_memory / memory_samples;
        }
    }

    [[nodiscard]] bool IsMemoryEvent(std::string_view event_name) const {
        std::string lower_name;
        lower_name.reserve(event_name.size());
        std::transform(event_name.begin(), event_name.end(), std::back_inserter(lower_name),
                       [](unsigned char c) { return std::tolower(c); });

        return lower_name.find("memory") != std::string::npos ||
               lower_name.find("heap") != std::string::npos ||
               lower_name.find("ram") != std::string::npos ||
               lower_name.find("kb") != std::string::npos ||
               lower_name.find("mb") != std::string::npos ||
               lower_name.find("gb") != std::string::npos;
    }

    void AnalyzeVFSOperations() {
        // 已经在ParseProfileData中统计
    }

    void CalculateTargetStatistics() {
        // 简化实现
    }

    void GenerateOptimizationSuggestions() {
        suggestions_.clear();

        // 1. Analyze long-running actions
        std::vector<std::shared_ptr<BuildEvent>> long_actions;
        for (const auto& event : events_) {
            if ((event->type == EventType::ACTION || event->type == EventType::EXECUTION) &&
                event->duration.count() / 1000000.0 > 30.0) {
                long_actions.emplace_back(event);
            }
        }

        if (!long_actions.empty()) {
            OptimizationSuggestion suggestion;
            suggestion.issue = "Long-running build actions detected";
            suggestion.severity = OptimizationSuggestion::Severity::HIGH;
            suggestion.estimated_improvement = 15.0;

            suggestion.affected_targets.reserve(std::min(long_actions.size(), size_t(5)));

            std::stringstream ss;
            ss << "The following actions took more than 30s:\n";
            for (size_t i = 0; i < std::min(long_actions.size(), size_t(5)); ++i) {
                const auto& action = long_actions[i];
                double secs = action->duration.count() / 1000000.0;
                ss << "  - " << action->name << ": " << secs << "s\n";
                suggestion.affected_targets.emplace_back(action->name);
            }
            ss << "\nRecommendations:\n";
            ss << "1. Consider splitting large targets into smaller ones\n";
            ss << "2. Check for unnecessary dependencies\n";
            ss << "3. Consider using remote execution or caching\n";

            suggestion.suggestion = std::move(ss).str();
            suggestions_.emplace_back(std::move(suggestion));
        }

        // 2. Analyze concurrency utilization
        if (stats_.max_concurrent_actions > 1 &&
            stats_.average_concurrency < stats_.max_concurrent_actions * 0.3) {
            OptimizationSuggestion suggestion;
            suggestion.issue = "Low build parallelism utilization";
            suggestion.severity = OptimizationSuggestion::Severity::MEDIUM;
            suggestion.estimated_improvement = 10.0;

            std::stringstream ss;
            ss << "Average concurrency: " << stats_.average_concurrency << "\n";
            ss << "Max concurrency: " << stats_.max_concurrent_actions << "\n";
            ss << "Utilization: "
               << (stats_.average_concurrency / static_cast<double>(stats_.max_concurrent_actions) * 100)
               << "%\n\n";
            ss << "Recommendations:\n";
            ss << "1. Increase --jobs parameter\n";
            ss << "2. Reduce serialization between targets by optimizing dependency structure\n";

            suggestion.suggestion = std::move(ss).str();
            suggestions_.emplace_back(std::move(suggestion));
        }

        // 3. Analyze cache efficiency
        if (stats_.cache_hit_rate < 50.0 && stats_.cache_hits + stats_.cache_misses > 10) {
            OptimizationSuggestion suggestion;
            suggestion.issue = "Low cache hit rate";
            suggestion.severity = OptimizationSuggestion::Severity::MEDIUM;
            suggestion.estimated_improvement = 20.0;

            std::stringstream ss;
            ss << "Cache hit rate: " << stats_.cache_hit_rate << "%\n";
            ss << "Cache hits: " << stats_.cache_hits << "\n";
            ss << "Cache misses: " << stats_.cache_misses << "\n\n";
            ss << "Recommendations:\n";
            ss << "1. Ensure --remote_cache is configured\n";
            ss << "2. Check cache server status and network connectivity\n";

            suggestion.suggestion = std::move(ss).str();
            suggestions_.emplace_back(std::move(suggestion));
        }

        // --- Enhanced recommendation engine (feature #3) ---
        GenerateScoredRecommendations();
    }

    // -----------------------------------------------------------------
    // Feature #3: Enhanced optimization recommendations engine
    // -----------------------------------------------------------------
    void GenerateScoredRecommendations() {
        std::vector<ScoredRecommendation> recs;

        // A. Targets with excessive compile time (> 30s)
        for (const auto& [target, time] : target_times_) {
            double secs = time.count() / 1000000.0;
            if (secs > 30.0) {
                ScoredRecommendation rec;
                std::ostringstream oss;
                oss << std::fixed << std::setprecision(1);
                oss << "Target " << target << " takes " << secs
                    << "s to compile. Consider splitting into smaller targets.";
                rec.message = oss.str();
                rec.estimated_impact = std::min(secs / 3.0, 100.0);  // scale: 30s -> 10, 300s -> 100
                recs.push_back(std::move(rec));
            }
        }

        // B. Targets with low cache hit rates
        for (const auto& event : events_) {
            if (IsCacheEvent(event->name)) {
                std::string target = ExtractTargetName(event->name);
                if (target.empty()) continue;

                size_t hits = 0;
                size_t misses = 0;
                for (const auto& e : events_) {
                    if (ExtractTargetName(e->name) == target && IsCacheEvent(e->name)) {
                        if (e->name.find("cache hit") != std::string::npos) {
                            hits++;
                        } else if (e->name.find("cache miss") != std::string::npos ||
                                   e->name.find("local execution") != std::string::npos) {
                            misses++;
                        }
                    }
                }
                double hit_rate = (hits + misses > 0)
                    ? static_cast<double>(hits) / (hits + misses) * 100.0
                    : 100.0;

                if (hit_rate < 20.0 && hits + misses > 3) {
                    ScoredRecommendation rec;
                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(0);
                    oss << "Target " << target << " has low cache hit rate (" << hit_rate
                        << "%). Check if remote caching is configured.";
                    rec.message = oss.str();
                    rec.estimated_impact = std::min((100.0 - hit_rate) * 0.5, 50.0);
                    recs.push_back(std::move(rec));
                }
            }
        }

        // C. Targets with excessive transitive dependencies
        for (const auto& [node, deps] : dependencies_) {
            std::string target = ExtractTargetName(node);
            if (target.empty()) continue;

            // Count unique transitive deps via BFS
            std::unordered_set<std::string> visited;
            std::queue<std::string> q;
            q.push(node);
            visited.insert(node);
            while (!q.empty()) {
                std::string cur = std::move(q.front());
                q.pop();
                auto it = dependencies_.find(cur);
                if (it != dependencies_.end()) {
                    for (const auto& dep : it->second) {
                        if (visited.insert(dep).second) {
                            q.push(dep);
                        }
                    }
                }
            }
            size_t transitive_count = visited.size() - 1;
            if (transitive_count > 200) {
                ScoredRecommendation rec;
                std::ostringstream oss;
                oss << "Target " << target << " has " << transitive_count
                    << " transitive deps. Consider reducing its dependency surface.";
                rec.message = oss.str();
                rec.estimated_impact = std::min(transitive_count / 10.0, 80.0);
                recs.push_back(std::move(rec));
            }
        }

        // D. Slow package loading
        for (const auto& event : events_) {
            if (event->type == EventType::PACKAGE_LOAD) {
                double secs = event->duration.count() / 1000000.0;
                if (secs > 5.0) {
                    ScoredRecommendation rec;
                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(1);
                    oss << "Package loading for " << event->name << " takes " << secs
                        << "s. Consider adding package_group constraints.";
                    rec.message = oss.str();
                    rec.estimated_impact = std::min(secs * 5.0, 40.0);
                    recs.push_back(std::move(rec));
                }
            }
        }

        // Sort by impact (highest first) and convert to OptimizationSuggestions
        std::sort(recs.begin(), recs.end());
        for (const auto& rec : recs) {
            OptimizationSuggestion suggestion;
            suggestion.issue = "Optimization opportunity";
            suggestion.suggestion = rec.message;
            suggestion.severity = rec.estimated_impact >= 50.0
                ? OptimizationSuggestion::Severity::HIGH
                : rec.estimated_impact >= 20.0
                    ? OptimizationSuggestion::Severity::MEDIUM
                    : OptimizationSuggestion::Severity::LOW;
            suggestion.estimated_improvement = rec.estimated_impact;
            suggestions_.emplace_back(std::move(suggestion));
        }
    }

    // -----------------------------------------------------------------
    // Feature #1: Build profile comparison (internal, call with lock held)
    // -----------------------------------------------------------------
    [[nodiscard]] ProfileComparison DoCompareProfiles(const std::string& old_profile_path,
                                                      const std::string& new_profile_path) const {
        ProfileComparison result;

        auto old_stats = LoadProfileStats(old_profile_path);
        auto new_stats = LoadProfileStats(new_profile_path);

        result.time_delta = new_stats.total_duration - old_stats.total_duration;

        if (old_stats.total_duration.count() > 0) {
            result.percentage_change =
                static_cast<double>(result.time_delta.count()) /
                static_cast<double>(old_stats.total_duration.count()) * 100.0;
        }

        // Cache comparison
        result.cache_comparison.old_hit_rate = old_stats.cache_hit_rate;
        result.cache_comparison.new_hit_rate = new_stats.cache_hit_rate;
        result.cache_comparison.delta = new_stats.cache_hit_rate - old_stats.cache_hit_rate;

        // Per-target regressions and improvements
        for (const auto& [target, new_time] : new_stats.target_times) {
            auto it = old_stats.target_times.find(target);
            if (it == old_stats.target_times.end()) continue;

            auto delta = new_time - it->second;
            double delta_secs = delta.count() / 1000000.0;
            double old_secs = it->second.count() / 1000000.0;
            double change_pct = (old_secs > 0.0) ? (delta_secs / old_secs * 100.0) : 0.0;

            if (delta_secs > 2.0 && change_pct > 10.0) {
                result.regressions.push_back(target);
            } else if (delta_secs < -2.0 && change_pct < -10.0) {
                result.improvements.push_back(target);
            }
        }

        return result;
    }

    // -----------------------------------------------------------------
    // Feature #2: Per-target build time breakdown (internal, call with lock held)
    // -----------------------------------------------------------------
    [[nodiscard]] std::vector<TargetBuildBreakdown> DoGetTargetBreakdown(size_t top_n) const {
        std::unordered_map<std::string, TargetBuildBreakdown> breakdown_map;

        for (const auto& event : events_) {
            std::string target = ExtractTargetName(event->name);
            if (target.empty()) continue;

            auto& bd = breakdown_map[target];
            bd.target = target;
            bd.total_time += event->duration;
            bd.action_count++;

            switch (event->type) {
                case EventType::ACTION:
                case EventType::EXECUTION:
                    // Distinguish compile vs link by rule name heuristic
                    if (event->rule.find("link") != std::string::npos) {
                        bd.link_time += event->duration;
                    } else {
                        bd.compile_time += event->duration;
                    }
                    break;
                case EventType::ANALYSIS:
                    bd.analysis_time += event->duration;
                    break;
                default:
                    break;
            }

            // Track bottleneck actions (any single action > 5s)
            double secs = event->duration.count() / 1000000.0;
            if (secs > 5.0) {
                std::ostringstream oss;
                oss << event->name << " (" << std::fixed << std::setprecision(1)
                    << secs << "s)";
                bd.bottleneck_actions.push_back(oss.str());
            }
        }

        // Compute percentage of total build time
        for (auto& [target, bd] : breakdown_map) {
            if (total_build_time_.count() > 0) {
                bd.percentage_of_total =
                    static_cast<double>(bd.total_time.count()) /
                    static_cast<double>(total_build_time_.count()) * 100.0;
            }
        }

        // Sort by total_time descending, take top_n
        std::vector<TargetBuildBreakdown> result;
        result.reserve(breakdown_map.size());
        for (auto& [target, bd] : breakdown_map) {
            result.push_back(std::move(bd));
        }
        std::sort(result.begin(), result.end(),
            [](const TargetBuildBreakdown& a, const TargetBuildBreakdown& b) {
                return a.total_time > b.total_time;
            });
        if (result.size() > top_n) {
            result.resize(top_n);
        }
        return result;
    }

    // -----------------------------------------------------------------
    // Feature #4: Build time trend tracking (internal, call with lock held)
    // -----------------------------------------------------------------
    [[nodiscard]] BuildTimeTrend DoGetBuildTimeTrend(const std::string& history_dir) const {
        BuildTimeTrend trend;

        fs::path hist_dir = history_dir;
        if (!hist_dir.is_absolute()) {
            hist_dir = fs::path(workspace_path_) / history_dir;
        }

        if (!fs::exists(hist_dir) || !fs::is_directory(hist_dir)) {
            return trend;
        }

        // Each entry in the history directory is expected to be a JSON file
        // named with a timestamp pattern: build_history_YYYYMMDD_HHMMSS.json
        std::regex filename_regex(R"(build_history_(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})\.json)");

        for (const auto& entry : fs::directory_iterator(hist_dir)) {
            if (!entry.is_regular_file()) continue;
            std::string fname = entry.path().filename().string();
            std::smatch matches;
            if (!std::regex_search(fname, matches, filename_regex)) continue;
            if (matches.size() < 7) continue;

            try {
                struct std::tm tm{};
                tm.tm_year = std::stoi(matches[1].str()) - 1900;
                tm.tm_mon  = std::stoi(matches[2].str()) - 1;
                tm.tm_mday = std::stoi(matches[3].str());
                tm.tm_hour = std::stoi(matches[4].str());
                tm.tm_min  = std::stoi(matches[5].str());
                tm.tm_sec  = std::stoi(matches[6].str());
                auto tp = std::chrono::system_clock::from_time_t(std::mktime(&tm));

                // Read the file to get total build time
                std::ifstream f(entry.path());
                if (!f.is_open()) continue;
                json data = json::parse(f);
                if (!data.contains("total_build_time_us")) continue;
                auto build_time = std::chrono::microseconds(data["total_build_time_us"].get<uint64_t>());

                trend.data_points.emplace_back(tp, build_time);
            } catch (const std::exception&) {
                continue;
            }
        }

        // Sort by timestamp
        std::sort(trend.data_points.begin(), trend.data_points.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

        // Compute linear regression slope (microseconds per day)
        if (trend.data_points.size() >= 2) {
            double n = static_cast<double>(trend.data_points.size());
            double sum_x = 0.0, sum_y = 0.0, sum_xy = 0.0, sum_xx = 0.0;

            // Use epoch seconds as x-values
            for (const auto& [tp, dur] : trend.data_points) {
                double x = static_cast<double>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                        tp.time_since_epoch()).count());
                double y = static_cast<double>(dur.count());
                sum_x  += x;
                sum_y  += y;
                sum_xy += x * y;
                sum_xx += x * x;
            }

            double denom = n * sum_xx - sum_x * sum_x;
            if (std::abs(denom) > 1e-12) {
                trend.slope = (n * sum_xy - sum_x * sum_y) / denom;
                // Convert slope from us/second to us/day
                trend.slope *= 86400.0;
            }

            trend.is_improving = trend.slope < 0.0;
        }

        return trend;
    }

    // -----------------------------------------------------------------
    // Feature #5: Critical path visualization JSON (internal, call with lock held)
    // -----------------------------------------------------------------
    [[nodiscard]] std::string DoGenerateCriticalPathJson() const {
        json root = json::object();
        json tasks = json::array();

        // Build a lookup of the earliest start time so we can normalize
        std::chrono::microseconds base_time{0};
        if (!events_.empty()) {
            auto it = std::min_element(events_.begin(), events_.end(),
                [](const auto& a, const auto& b) {
                    return a->start_time < b->start_time;
                });
            base_time = (*it)->start_time;
        }

        for (const auto& cp_node : critical_path_) {
            for (const auto& event_name : cp_node.path) {
                // Find matching event
                for (const auto& event : events_) {
                    if (event->name != event_name) continue;

                    json task = json::object();
                    task["name"] = event->name;
                    task["category"] = event->category;
                    task["rule"] = event->rule;

                    // Normalized start (ms offset from base)
                    double start_ms = static_cast<double>(
                        (event->start_time - base_time).count()) / 1000.0;
                    double dur_ms = static_cast<double>(event->duration.count()) / 1000.0;

                    task["start_ms"] = start_ms;
                    task["duration_ms"] = dur_ms;
                    task["percentage_of_total"] = event->percentage_of_total;

                    // Event type as string for UI coloring
                    const char* type_str = "OTHER";
                    switch (event->type) {
                        case EventType::ACTION:       type_str = "ACTION"; break;
                        case EventType::PACKAGE_LOAD: type_str = "PACKAGE_LOAD"; break;
                        case EventType::ANALYSIS:     type_str = "ANALYSIS"; break;
                        case EventType::EXECUTION:    type_str = "EXECUTION"; break;
                        case EventType::VFS:          type_str = "VFS"; break;
                        default: break;
                    }
                    task["type"] = type_str;
                    task["thread_id"] = event->thread_id;

                    tasks.push_back(std::move(task));
                    break;  // first match is enough
                }
            }
        }

        root["tasks"] = tasks;

        // Also include a summary of the critical path
        json paths = json::array();
        for (const auto& cp_node : critical_path_) {
            json path_obj = json::object();
            path_obj["event_name"] = cp_node.event_name;
            path_obj["cumulative_duration_ms"] =
                static_cast<double>(cp_node.cumulative_duration.count()) / 1000.0;
            path_obj["rule_type"] = cp_node.rule_type;
            path_obj["path"] = cp_node.path;
            paths.push_back(std::move(path_obj));
        }
        root["critical_paths"] = paths;

        // Phase breakdown for flame graph
        json phases = json::object();
        phases["loading_ms"]     = static_cast<double>(stats_.loading_duration.count()) / 1000.0;
        phases["analysis_ms"]   = static_cast<double>(stats_.analysis_duration.count()) / 1000.0;
        phases["execution_ms"]  = static_cast<double>(stats_.execution_duration.count()) / 1000.0;
        phases["vfs_ms"]        = static_cast<double>(stats_.vfs_duration.count()) / 1000.0;
        phases["other_ms"]      = static_cast<double>(stats_.other_duration.count()) / 1000.0;
        phases["total_ms"]      = static_cast<double>(stats_.total_duration.count()) / 1000.0;
        root["phases"] = phases;

        // Concurrency info
        json concurrency = json::object();
        concurrency["max_concurrent_actions"] = stats_.max_concurrent_actions;
        concurrency["average_concurrency"] = stats_.average_concurrency;
        concurrency["cache_hit_rate"] = stats_.cache_hit_rate;
        root["concurrency"] = concurrency;

        return root.dump(2);
    }

private:
    // Helper: lightweight profile stats for comparison (feature #1)
    struct LightweightProfileStats {
        std::chrono::microseconds total_duration{0};
        double cache_hit_rate{0.0};
        std::unordered_map<std::string, std::chrono::microseconds> target_times;
    };

    [[nodiscard]] LightweightProfileStats LoadProfileStats(const std::string& profile_path) const {
        LightweightProfileStats stats;

        std::string actual_path = profile_path;
        if (!fs::path(actual_path).is_absolute() &&
            !workspace_path_.empty() && workspace_path_ != ".") {
            actual_path = fs::path(workspace_path_) / profile_path;
        }

        if (!fs::exists(actual_path)) {
            return stats;
        }

        try {
            std::ifstream f(actual_path);
            if (!f.is_open()) return stats;
            json data = json::parse(f);

            if (!data.contains("traceEvents")) return stats;

            const auto& events = data["traceEvents"];
            std::chrono::microseconds min_time{UINT64_MAX};
            std::chrono::microseconds max_time{0};
            size_t hits = 0, misses = 0;

            for (const auto& event : events) {
                if (!event.contains("ts") || !event.contains("dur") || !event.contains("name")) {
                    continue;
                }

                auto start = std::chrono::microseconds(event["ts"].get<uint64_t>());
                auto dur   = std::chrono::microseconds(event["dur"].get<uint64_t>());

                if (start < min_time) min_time = start;
                auto end = start + dur;
                if (end > max_time) max_time = end;

                std::string name = event["name"].get<std::string>();

                // Cache tracking
                std::string lower_name = name;
                std::transform(lower_name.begin(), lower_name.end(),
                               lower_name.begin(), ::tolower);
                if (lower_name.find("cache hit") != std::string::npos) {
                    hits++;
                } else if (lower_name.find("cache miss") != std::string::npos ||
                           lower_name.find("local execution") != std::string::npos) {
                    misses++;
                }

                // Per-target time tracking
                std::string target = ExtractTargetName(name);
                if (!target.empty()) {
                    stats.target_times[target] += dur;
                }
            }

            if (min_time.count() < UINT64_MAX) {
                stats.total_duration = max_time - min_time;
            }
            if (hits + misses > 0) {
                stats.cache_hit_rate = static_cast<double>(hits) / (hits + misses) * 100.0;
            }
        } catch (const std::exception&) {
            // Return partial stats
        }
        return stats;
    }

    void ExportReports() {
        if (!is_analyzed_) {
            return;
        }

        try {
            export_directory_ = EnsureDirectoryExists(export_directory_);

            std::string timestamp = GenerateTimestamp();

            // 生成文本报告
            std::string report_filename = export_directory_ + "/build_analysis_" + timestamp + ".txt";
            std::ofstream report_file(report_filename);
            if (report_file.is_open()) {
                std::stringstream report;
                report << "===========================================================\n";
                report << "              BAZEL BUILD TIME ANALYSIS REPORT             \n";
                report << "===========================================================\n\n";
                report << "Workspace: " << workspace_path_ << "\n";
                report << "Bazel Binary: " << bazel_binary_ << "\n";
                report << "Profile File: " << profile_path_ << "\n";
                report << "Generated: " << timestamp << "\n\n";

                report << "Total Build Time: " << total_build_time_.count() / 1000000.0 << "s\n";
                report << "Total Events: " << events_.size() << "\n\n";

                report_file << report.str();
                report_file.close();
                analysis_result_.report_path = std::move(report_filename);
            }

            // 导出CSV
            std::string csv_filename = export_directory_ + "/build_events_" + timestamp + ".csv";
            if (ExportToCSV(csv_filename)) {
                analysis_result_.csv_path = std::move(csv_filename);
            }

        } catch (const std::exception&) {
            // 忽略导出错误
        }
    }

    [[nodiscard]] std::string GenerateTimestamp() const {
        auto now = std::chrono::system_clock::now();
        auto in_time_t = std::chrono::system_clock::to_time_t(now);

        std::tm tm_buf{};
#if defined(_WIN32)
        localtime_s(&tm_buf, &in_time_t);
#else
        localtime_r(&in_time_t, &tm_buf);
#endif

        std::stringstream ss;
        ss << std::put_time(&tm_buf, "%Y%m%d_%H%M%S");
        return ss.str();
    }

    [[nodiscard]] std::string EnsureDirectoryExists(const std::string& dir_path) const {
        try {
            fs::path path(dir_path);
            if (!fs::exists(path)) {
                fs::create_directories(path);
            }
            return fs::absolute(path).string();
        } catch (const std::exception&) {
            return dir_path;
        }
    }

    [[nodiscard]] bool ExportToCSV(const std::string& csv_path) const {
        if (!is_analyzed_) {
            return false;
        }

        try {
            std::ofstream csv_file(csv_path);
            if (!csv_file.is_open()) {
                return false;
            }

            csv_file << "EventName,EventType,StartTime(us),Duration(us),"
                     << "ThreadID,Category,PercentageOfTotal,Rule\n";

            for (const auto& event : events_) {
                const char* type_str;
                switch (event->type) {
                    case EventType::ACTION: type_str = "ACTION"; break;
                    case EventType::PACKAGE_LOAD: type_str = "PACKAGE_LOAD"; break;
                    case EventType::ANALYSIS: type_str = "ANALYSIS"; break;
                    case EventType::EXECUTION: type_str = "EXECUTION"; break;
                    case EventType::VFS: type_str = "VFS"; break;
                    default: type_str = "OTHER"; break;
                }

                std::string escaped_name = event->name;
                std::replace(escaped_name.begin(), escaped_name.end(), ',', ';');
                std::replace(escaped_name.begin(), escaped_name.end(), '\"', '\'');

                csv_file << "\"" << escaped_name << "\","
                         << type_str << ","
                         << event->start_time.count() << ","
                         << event->duration.count() << ","
                         << event->thread_id << ","
                         << event->category << ","
                         << std::fixed << std::setprecision(2) << event->percentage_of_total << ","
                         << "\"" << event->rule << "\"\n";
            }

            csv_file.close();
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }
};

// BuildTimeAnalyzer 公共接口实现
BuildTimeAnalyzer::BuildTimeAnalyzer(const std::string& workspace_path,
                                     const std::string& bazel_binary)
    : impl_(std::make_unique<Impl>(workspace_path, bazel_binary)) {}

BuildTimeAnalyzer::~BuildTimeAnalyzer() = default;

void BuildTimeAnalyzer::SetWorkspacePath(const std::string& workspace_path) {
    impl_->SetWorkspacePath(workspace_path);
}

void BuildTimeAnalyzer::SetBazelBinary(const std::string& bazel_binary) {
    impl_->SetBazelBinary(bazel_binary);
}

void BuildTimeAnalyzer::SetBuildTargets(const std::vector<std::string>& targets) {
    impl_->SetBuildTargets(targets);
}

[[nodiscard]] AnalysisResult BuildTimeAnalyzer::RunFullAnalysis(const std::vector<std::string>& targets,
                                                 bool force_regenerate) {
    return impl_->RunFullAnalysis(targets, force_regenerate);
}

[[nodiscard]] std::vector<CriticalPathNode> BuildTimeAnalyzer::GetCriticalPath() const {
    return impl_->GetCriticalPath();
}

[[nodiscard]] std::vector<OptimizationSuggestion> BuildTimeAnalyzer::GetOptimizationSuggestions() const {
    return impl_->GetOptimizationSuggestions();
}

[[nodiscard]] BuildPhaseStats BuildTimeAnalyzer::GetBuildStats() const {
    return impl_->GetBuildStats();
}

[[nodiscard]] ParseStatistics BuildTimeAnalyzer::GetParseStatistics() const {
    return impl_->GetParseStatistics();
}

[[nodiscard]] ProfileComparison BuildTimeAnalyzer::CompareProfiles(
        const std::string& old_profile_path,
        const std::string& new_profile_path) const {
    return impl_->CompareProfiles(old_profile_path, new_profile_path);
}

[[nodiscard]] std::vector<TargetBuildBreakdown> BuildTimeAnalyzer::GetTargetBreakdown(
        size_t top_n) const {
    return impl_->GetTargetBreakdown(top_n);
}

[[nodiscard]] BuildTimeTrend BuildTimeAnalyzer::GetBuildTimeTrend(
        const std::string& history_dir) const {
    return impl_->GetBuildTimeTrend(history_dir);
}

[[nodiscard]] std::string BuildTimeAnalyzer::GenerateCriticalPathJson() const {
    return impl_->GenerateCriticalPathJson();
}

void BuildTimeAnalyzer::ClearAnalysis() {
    impl_->ClearAnalysis();
}

} // namespace bazel_analyzer
