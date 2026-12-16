#include "SourceAnalyzer.h"
#include <fstream>
#include <algorithm>
#include <stack>
#include <string>
#include <filesystem>
#include <future>
#include <chrono>
#include <sstream>
#include <cstdint>
#include <atomic>
#include <thread>

namespace fs = std::filesystem;

namespace {

std::string GetFileName(const std::string& file_path) {
    return fs::path(file_path).filename().string();
}

void MergeIncludes(const std::unordered_set<std::string>& includes, TargetAnalysis& analysis) {
    analysis.included_headers.insert(includes.begin(), includes.end());
    for (const auto& include : includes) {
        analysis.included_header_names.insert(GetFileName(include));
    }
}

bool IsLikelyHeaderInclude(const std::string& include_name) {
    const auto extension_pos = include_name.find_last_of('.');
    if (extension_pos == std::string::npos) {
        return false;
    }
    const std::string ext = include_name.substr(extension_pos);
    return ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx" || ext == ".inl" || ext == ".inc";
}

}  // namespace

// 系统 include 路径前缀：这些前缀开头的 include 视为系统头文件
const std::unordered_set<std::string> SourceAnalyzer::kSystemIncludePrefixes = {
    "std=", "boost/", "absl/", "google/", "gmock/", "gtest/",
    "openssl/", "ssl/", "crypto/", "zlib/", "curl/",
    "json/", "protobuf/", "grpc/", "re2/", "icu",
    "llvm/", "clang/"
};

SourceAnalyzer::SourceAnalyzer(const std::unordered_map<std::string, BazelTarget>& targets, const std::string workspace_path)
    : workspace_path_(workspace_path), targets_(targets) {
    for (const auto& [target_name, target] : targets_) {
        for (const auto& hdr : target.hdrs) {
            const std::string extension = GetFileExtension(hdr);
            if (IsHeaderFileExtension(extension)) {
                provided_header_to_targets_[GetFileName(hdr)].insert(target_name);
            }
        }
        for (const auto& src : target.srcs) {
            const std::string extension = GetFileExtension(src);
            if (IsHeaderFileExtension(extension)) {
                provided_header_to_targets_[GetFileName(src)].insert(target_name);
            }
        }
    }
}

SourceAnalyzer::~SourceAnalyzer() {
}

// =============================================================================
// 1. Parallel file parsing
// =============================================================================

void SourceAnalyzer::AnalyzeTargetsParallel(const std::vector<std::string>& target_names, size_t max_threads) {
    if (target_names.empty()) {
        return;
    }

    const size_t hardware_concurrency = std::thread::hardware_concurrency();
    const size_t effective_threads = (max_threads == 0)
        ? std::min(hardware_concurrency, target_names.size())
        : std::min(max_threads, target_names.size());

    if (effective_threads <= 1 || target_names.size() <= 1) {
        for (const auto& name : target_names) {
            AnalyzeTarget(name);
        }
        return;
    }

    LOG_INFO("Parallel analyzing " + std::to_string(target_names.size()) +
             " targets with " + std::to_string(effective_threads) + " threads");

    std::vector<std::future<void>> futures;
    futures.reserve(effective_threads);

    // Distribute targets across threads using a shared index
    std::atomic<size_t> next_index{0};

    auto worker = [&]() {
        while (true) {
            size_t idx = next_index.fetch_add(1);
            if (idx >= target_names.size()) {
                break;
            }
            try {
                AnalyzeTarget(target_names[idx]);
            } catch (const std::exception& e) {
                LOG_ERROR("Error analyzing target " + target_names[idx] + ": " + e.what());
            }
        }
    };

    for (size_t i = 0; i < effective_threads; ++i) {
        futures.push_back(std::async(std::launch::async, worker));
    }

    for (auto& f : futures) {
        f.get();
    }

    LOG_INFO("Parallel analysis completed for " + std::to_string(target_names.size()) + " targets");
}

// =============================================================================
// 2. File change detection
// =============================================================================

std::chrono::system_clock::time_point SourceAnalyzer::GetTargetLatestModTime(
    const std::string& target_name) const {
    auto target_it = targets_.find(target_name);
    if (target_it == targets_.end()) {
        return {};
    }

    std::chrono::system_clock::time_point latest;
    const auto& target = target_it->second;

    auto check_file = [&](const std::string& file_ref) {
        std::string resolved;
        {
            // Use the resolve helper, but we are in a const method so read the
            // cached map without modifying it (ResolveWorkspacePath may cache).
            // Instead, do a lightweight resolution inline.
            fs::path p(file_ref);
            if (p.is_absolute() && fs::exists(p)) {
                resolved = p.string();
            } else {
                auto candidate = fs::path(workspace_path_) / p;
                if (fs::exists(candidate)) {
                    resolved = candidate.string();
                } else if (fs::exists(p)) {
                    resolved = p.string();
                }
            }
        }
        if (resolved.empty()) return;

        std::error_code ec;
        auto ftime = fs::last_write_time(resolved, ec);
        if (!ec) {
            auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
            if (sctp > latest) {
                latest = sctp;
            }
        }
    };

    for (const auto& hdr : target.hdrs) check_file(hdr);
    for (const auto& src : target.srcs) check_file(src);

    return latest;
}

bool SourceAnalyzer::IsTargetStale(const std::string& target_name) const {
    // Check if analyzed at all (quick check under lock)
    {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        if (analyzed_targets_.find(target_name) == analyzed_targets_.end()) {
            return true;
        }
        if (analysis_timestamps_.find(target_name) == analysis_timestamps_.end()) {
            return true;
        }
    }

    // Get current modification times (filesystem IO outside lock -- no mutex held)
    auto current_mod_time = GetTargetLatestModTime(target_name);

    // Compare with cached timestamp (re-acquire lock for the comparison)
    std::lock_guard<std::mutex> lock(analysis_mutex_);
    auto ts_it = analysis_timestamps_.find(target_name);
    if (ts_it == analysis_timestamps_.end()) {
        return true;
    }
    return current_mod_time > ts_it->second;
}

std::vector<std::string> SourceAnalyzer::GetStaleTargets() const {
    std::vector<std::string> stale;
    for (const auto& [target_name, _] : targets_) {
        if (IsTargetStale(target_name)) {
            stale.push_back(target_name);
        }
    }
    return stale;
}

// =============================================================================
// 3. Improved include resolution
// =============================================================================

std::string SourceAnalyzer::ResolveRelativeInclude(
    const std::string& include_path, const std::string& base_dir) const {
    if (include_path.empty() || base_dir.empty()) {
        return include_path;
    }

    // Try resolution relative to the including file's directory
    fs::path candidate = fs::path(base_dir) / include_path;
    std::error_code ec;
    if (fs::exists(candidate, ec) && !ec) {
        return candidate.string();
    }

    // Try workspace-relative resolution
    fs::path workspace_candidate = fs::path(workspace_path_) / include_path;
    if (fs::exists(workspace_candidate, ec) && !ec) {
        return workspace_candidate.string();
    }

    // Return the original include path as-is; downstream code will try ResolveWorkspacePath
    return include_path;
}

bool SourceAnalyzer::IsSystemInclude(const std::string& include_path) const {
    for (const auto& prefix : kSystemIncludePrefixes) {
        if (include_path.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    return false;
}

void SourceAnalyzer::ExtractIncludesFromLine(
    const std::string& line, std::unordered_set<std::string>& includes) const {
    const size_t include_pos = line.find("#include");
    if (include_pos == std::string::npos) {
        return;
    }

    // Check for angle-bracket includes: #include <...>
    const size_t first_angle = line.find('<', include_pos);
    if (first_angle != std::string::npos) {
        const size_t second_angle = line.find('>', first_angle + 1);
        if (second_angle != std::string::npos && second_angle > first_angle + 1) {
            // System include; we record it for completeness but downstream
            // consumers can use IsSystemInclude() to filter.
            std::string header = line.substr(first_angle + 1, second_angle - first_angle - 1);
            includes.insert(std::move(header));
            return;
        }
    }

    // Check for quoted includes: #include "..."
    const size_t first_quote = line.find('"', include_pos);
    if (first_quote == std::string::npos) {
        return;
    }

    const size_t second_quote = line.find('"', first_quote + 1);
    if (second_quote == std::string::npos || second_quote <= first_quote + 1) {
        return;
    }

    includes.insert(line.substr(first_quote + 1, second_quote - first_quote - 1));
}

void SourceAnalyzer::ExtractIncludesFromLineWithContext(
    const std::string& line,
    const std::string& including_file_dir,
    std::unordered_set<std::string>& includes) {
    const size_t include_pos = line.find("#include");
    if (include_pos == std::string::npos) {
        return;
    }

    // Angle-bracket includes: #include <...>
    const size_t first_angle = line.find('<', include_pos);
    if (first_angle != std::string::npos) {
        const size_t second_angle = line.find('>', first_angle + 1);
        if (second_angle != std::string::npos && second_angle > first_angle + 1) {
            std::string header = line.substr(first_angle + 1, second_angle - first_angle - 1);
            // Mark system includes with a prefix so callers can distinguish
            includes.insert("<" + header + ">");
            return;
        }
    }

    // Quoted includes: #include "..."
    const size_t first_quote = line.find('"', include_pos);
    if (first_quote == std::string::npos) {
        return;
    }

    const size_t second_quote = line.find('"', first_quote + 1);
    if (second_quote == std::string::npos || second_quote <= first_quote + 1) {
        return;
    }

    std::string include_path = line.substr(first_quote + 1, second_quote - first_quote - 1);

    // Try relative path resolution from the including file's directory
    std::string resolved = ResolveRelativeInclude(include_path, including_file_dir);
    includes.insert(std::move(resolved));
}

bool SourceAnalyzer::ParseIncludesFromFileWithContext(
    const std::string& resolved_path,
    const std::string& including_file_dir,
    std::unordered_set<std::string>& includes,
    std::string& file_name) {
    if (resolved_path.empty()) {
        return false;
    }

    // Fast-path: check cache with shared (reader) lock
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = parsed_includes_cache_.find(resolved_path);
        if (cache_it != parsed_includes_cache_.end()) {
            includes = cache_it->second;
            if (file_name.empty()) {
                file_name = GetFileName(resolved_path);
            }
            return true;
        }
    }

    // Filesystem I/O outside any lock
    std::ifstream file(resolved_path);
    if (!file.is_open()) {
        bool should_warn = false;
        {
            std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
            should_warn = warned_unreadable_files_.insert(resolved_path).second;
        }
        if (should_warn) {
            LOG_WARN("Cannot open file: " + resolved_path);
        }
        return false;
    }

    std::unordered_set<std::string> parsed_includes;
    std::string line;
    while (std::getline(file, line)) {
        ExtractIncludesFromLineWithContext(line, including_file_dir, parsed_includes);
    }

    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        parsed_includes_cache_[resolved_path] = parsed_includes;
    }

    includes = std::move(parsed_includes);
    if (file_name.empty()) {
        file_name = GetFileName(resolved_path);
    }
    return true;
}

// =============================================================================
// Core analysis (existing, enhanced to record timestamps)
// =============================================================================

void SourceAnalyzer::AnalyzeTarget(const std::string& target_name) {
    const auto start_time = std::chrono::steady_clock::now();
    auto target_it = targets_.find(target_name);
    if (target_it == targets_.end()) {
        LOG_WARN("Target not found: " + target_name);
        return;
    }

    const auto& target = target_it->second;
    TargetAnalysis analysis;

    // 首先收集目标提供的头文件
    for (const auto& hdrs : target.hdrs) {
        std::string extension = GetFileExtension(hdrs);
        if (IsHeaderFileExtension(extension)) {
            analysis.provided_headers.insert(GetFileName(hdrs));

            HeaderInfo hdr_info;
            if (ParseHeaderFile(hdrs, hdr_info)) {
                MergeIncludes(hdr_info.includes, analysis);
                RecursivelyAnalyzeHeaderIncludes(hdrs, hdr_info.includes, analysis);
            }
        }
    }

    // 分析所有源文件
    for (const auto& src : target.srcs) {
        std::string extension = GetFileExtension(src);
        if (IsSourceFileExtension(extension)) {
            SourceInfo src_info;
            if (ParseSourceFile(src, src_info)) {
                MergeIncludes(src_info.includes, analysis);
                RecursivelyAnalyzeHeaderIncludes(src, src_info.includes, analysis);
            }
        }
        else if (IsHeaderFileExtension(extension)) {
            HeaderInfo hdr_info;
            if (ParseHeaderFile(src, hdr_info)) {
                analysis.provided_headers.insert(GetFileName(src));
                MergeIncludes(hdr_info.includes, analysis);
                RecursivelyAnalyzeHeaderIncludes(src, hdr_info.includes, analysis);
            }
        }
    }

    // 记录分析时文件的最新修改时间
    auto latest_mod = GetTargetLatestModTime(target_name);

    // 缓存分析结果
    std::lock_guard<std::mutex> lock(analysis_mutex_);
    target_analysis_[target_name] = std::move(analysis);
    analyzed_targets_.insert(target_name);
    analysis_timestamps_[target_name] = latest_mod;

    const auto end_time = std::chrono::steady_clock::now();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    std::lock_guard<std::mutex> stats_lock(stats_mutex_);
    runtime_stats_.analyze_target_ms += elapsed_ms;
    runtime_stats_.analyzed_target_count += 1;
}

void SourceAnalyzer::RecursivelyAnalyzeHeaderIncludes([[maybe_unused]] const std::string& source_file,
                                                    const std::unordered_set<std::string>& direct_includes,
                                                    TargetAnalysis& analysis) {
    for (const auto& header : direct_includes) {
        // Skip system includes wrapped in angle brackets
        if (header.size() >= 2 && header.front() == '<' && header.back() == '>') {
            continue;
        }
        if (!IsLikelyHeaderInclude(header)) {
            continue;
        }
        const auto& recursive_includes = GetRecursiveHeaderIncludes(header);
        MergeIncludes(recursive_includes, analysis);
    }
}

const std::unordered_set<std::string>& SourceAnalyzer::GetRecursiveHeaderIncludes(
    const std::string& header_name) {
    const std::string header_path = FindHeaderPath(header_name);
    if (header_path.empty()) {
        static const std::unordered_set<std::string> empty_set;
        return empty_set;
    }

    // Fast-path: shared (reader) lock for cache lookup
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = recursive_header_includes_cache_.find(header_path);
        if (cache_it != recursive_header_includes_cache_.end()) {
            return cache_it->second;
        }
    }

    // Computation outside any lock -- filesystem I/O
    std::unordered_set<std::string> visited_headers;
    std::unordered_set<std::string> aggregate_includes;
    std::stack<std::string> to_analyze;
    to_analyze.push(header_path);

    while (!to_analyze.empty()) {
        std::string current_header_path = to_analyze.top();
        to_analyze.pop();

        if (!visited_headers.insert(current_header_path).second) {
            continue;
        }

        HeaderInfo hdr_info;
        if (!ParseHeaderFile(current_header_path, hdr_info)) {
            continue;
        }

        for (const auto& include : hdr_info.includes) {
            // Skip system includes
            if (include.size() >= 2 && include.front() == '<' && include.back() == '>') {
                continue;
            }
            if (!aggregate_includes.insert(include).second) {
                continue;
            }
            if (!IsLikelyHeaderInclude(include)) {
                continue;
            }
            const std::string include_path = FindHeaderPath(include);
            if (!include_path.empty()) {
                to_analyze.push(include_path);
            }
        }
    }

    // Exclusive lock to write into cache
    std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
    auto [inserted_it, _] =
        recursive_header_includes_cache_.emplace(header_path, std::move(aggregate_includes));
    return inserted_it->second;
}

std::string SourceAnalyzer::FindHeaderPath(const std::string& header_name) {
    // Fast-path: shared lock for cache lookup
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = header_path_cache_.find(header_name);
        if (cache_it != header_path_cache_.end()) {
            return cache_it->second;
        }
    }

    const std::string resolved_path = ResolveWorkspacePath(header_name);
    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        header_path_cache_[header_name] = resolved_path;
    }
    return resolved_path;
}

std::string SourceAnalyzer::ResolveWorkspacePath(const std::string& file_path) const {
    if (file_path.empty()) {
        return "";
    }

    // Fast-path: shared lock for cache lookup
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        const auto cache_it = resolved_path_cache_.find(file_path);
        if (cache_it != resolved_path_cache_.end()) {
            return cache_it->second;
        }
    }

    // Filesystem I/O outside any lock
    const fs::path input_path(file_path);
    std::string resolved_path;
    if (input_path.is_absolute() && fs::exists(input_path)) {
        resolved_path = input_path.string();
    } else {
        const fs::path workspace_candidate = fs::path(workspace_path_) / input_path;
        if (fs::exists(workspace_candidate)) {
            resolved_path = workspace_candidate.string();
        } else if (fs::exists(input_path)) {
            resolved_path = input_path.string();
        }
    }

    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        resolved_path_cache_[file_path] = resolved_path;
    }
    return resolved_path;
}

bool SourceAnalyzer::ParseSourceFile(const std::string& file_path, SourceInfo& result) {
    const std::string resolved_path = ResolveWorkspacePath(file_path);
    result.file_name = GetFileName(file_path);
    result.path = resolved_path.empty() ? file_path : resolved_path;
    return ParseIncludesFromFile(result.path, result.includes, result.file_name);
}

bool SourceAnalyzer::ParseHeaderFile(const std::string& file_path, HeaderInfo& result) {
    const std::string resolved_path = ResolveWorkspacePath(file_path);
    result.file_name = GetFileName(file_path);
    result.path = resolved_path.empty() ? file_path : resolved_path;
    return ParseIncludesFromFile(result.path, result.includes, result.file_name);
}

bool SourceAnalyzer::ParseIncludesFromFile(
    const std::string& resolved_path,
    std::unordered_set<std::string>& includes,
    std::string& file_name) {
    const auto start_time = std::chrono::steady_clock::now();
    if (resolved_path.empty()) {
        return false;
    }

    // Fast-path: shared lock for cache lookup
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = parsed_includes_cache_.find(resolved_path);
        if (cache_it != parsed_includes_cache_.end()) {
            includes = cache_it->second;
            if (file_name.empty()) {
                file_name = GetFileName(resolved_path);
            }
            return true;
        }
    }

    // Filesystem I/O outside any lock
    std::ifstream file(resolved_path);
    if (!file.is_open()) {
        bool should_warn = false;
        {
            std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
            should_warn = warned_unreadable_files_.insert(resolved_path).second;
        }
        if (should_warn) {
            LOG_WARN("Cannot open file: " + resolved_path);
        }
        return false;
    }

    std::unordered_set<std::string> parsed_includes;
    std::string line;
    while (std::getline(file, line)) {
        ExtractIncludesFromLine(line, parsed_includes);
    }

    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        parsed_includes_cache_[resolved_path] = parsed_includes;
    }

    includes = std::move(parsed_includes);
    if (file_name.empty()) {
        file_name = GetFileName(resolved_path);
    }
    const auto end_time = std::chrono::steady_clock::now();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
    std::lock_guard<std::mutex> stats_lock(stats_mutex_);
    runtime_stats_.parse_file_ms += elapsed_ms;
    runtime_stats_.parsed_file_count += 1;
    return true;
}

bool SourceAnalyzer::IsHeaderUsed(const std::string& target_name, const std::string& header_path) {
    EnsureTargetAnalyzed(target_name);

    std::lock_guard<std::mutex> lock(analysis_mutex_);
    auto it = target_analysis_.find(target_name);
    if (it == target_analysis_.end()) {
        return false;
    }

    return it->second.included_header_names.find(GetFileName(header_path)) !=
           it->second.included_header_names.end();
}

bool SourceAnalyzer::IsDependencyNeeded(const std::string& target_name, const std::string& dependency) {
    const auto start_time = std::chrono::steady_clock::now();
    auto record_stats = [&]() {
        const auto end_time = std::chrono::steady_clock::now();
        const double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
        std::lock_guard<std::mutex> stats_lock(stats_mutex_);
        runtime_stats_.dependency_check_ms += elapsed_ms;
        runtime_stats_.dependency_check_count += 1;
    };

    if (target_name == dependency) {
        LOG_DEBUG("Self-dependency detected: " + target_name);
        record_stats();
        return false;
    }

    const std::string cache_key = target_name + '\n' + dependency;
    // Fast-path: check dependency_needed_cache_ under shared lock
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = dependency_needed_cache_.find(cache_key);
        if (cache_it != dependency_needed_cache_.end()) {
            record_stats();
            return cache_it->second;
        }
    }

    // Ensure the target is analyzed.  This acquires and releases analysis_mutex_
    // internally; no lock nesting here.
    EnsureTargetAnalyzed(target_name);

    // Now read target_analysis_ under analysis_mutex_ and write to cache under cache_mutex_.
    // Lock ordering: analysis_mutex_ -> cache_mutex_ (never reversed).
    std::lock_guard<std::mutex> analysis_lock(analysis_mutex_);
    const auto target_it = target_analysis_.find(target_name);
    if (target_it == target_analysis_.end()) {
        std::unique_lock<std::shared_mutex> cache_exclusive_lock(cache_mutex_);
        dependency_needed_cache_[cache_key] = false;
        record_stats();
        return false;
    }

    const auto& target_header_names = target_it->second.included_header_names;
    if (target_header_names.empty()) {
        LOG_DEBUG("Target " + target_name + " includes no headers");
        std::unique_lock<std::shared_mutex> cache_exclusive_lock(cache_mutex_);
        dependency_needed_cache_[cache_key] = false;
        record_stats();
        return false;
    }

    LOG_DEBUG("Checking if " + target_name + " needs " + dependency);
    LOG_DEBUG("Target includes " + std::to_string(target_header_names.size()) + " headers");
    for (const auto& included_header : target_header_names) {
        const auto provider_it = provided_header_to_targets_.find(included_header);
        if (provider_it != provided_header_to_targets_.end() &&
            provider_it->second.find(dependency) != provider_it->second.end()) {
            LOG_DEBUG("Target " + target_name + " uses header " + included_header + " from " + dependency);
            std::unique_lock<std::shared_mutex> cache_exclusive_lock(cache_mutex_);
            dependency_needed_cache_[cache_key] = true;
            record_stats();
            return true;
        }
    }

    LOG_DEBUG("Dependency " + dependency + " is NOT needed by " + target_name);
    std::unique_lock<std::shared_mutex> cache_exclusive_lock(cache_mutex_);
    dependency_needed_cache_[cache_key] = false;
    record_stats();
    return false;
}

std::vector<RemovableDependency> SourceAnalyzer::GetRemovableDependencies(const std::string& target_name) {
    const auto start_time = std::chrono::steady_clock::now();
    auto record_stats = [&]() {
        const auto end_time = std::chrono::steady_clock::now();
        const double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
        std::lock_guard<std::mutex> stats_lock(stats_mutex_);
        runtime_stats_.removable_scan_ms += elapsed_ms;
    };

    // Fast-path: shared lock for cache lookup
    std::vector<RemovableDependency> cached_deps;
    bool cache_hit = false;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = removable_dependencies_cache_.find(target_name);
        if (cache_it != removable_dependencies_cache_.end()) {
            cached_deps = cache_it->second;
            cache_hit = true;
        }
    }
    if (cache_hit) {
        record_stats();
        return cached_deps;
    }

    // Computation outside cache_mutex_ -- IsDependencyNeeded acquires locks internally
    std::vector<RemovableDependency> removable_deps;

    auto target_it = targets_.find(target_name);
    if (target_it == targets_.end()) {
        LOG_WARN("Target not found: " + target_name);
        record_stats();
        return removable_deps;
    }

    const auto& target = target_it->second;

    LOG_DEBUG("Checking removable dependencies for target: " + target_name);
    LOG_DEBUG("Target has " + std::to_string(target.deps.size()) + " dependencies");

    for (const auto& dep : target.deps) {
        LOG_DEBUG("Checking dependency: " + dep);

        if (dep == target_name) {
            LOG_DEBUG("Found self-dependency: " + target_name + " -> " + dep);
            removable_deps.push_back({
                target_name,
                dep,
                "Self-dependency should not exist",
                ConfidenceLevel::HIGH
            });
            continue;
        }

        if (!IsDependencyNeeded(target_name, dep)) {
            LOG_INFO("Found removable dependency: " + target_name + " -> " + dep);
            removable_deps.push_back({
                target_name,
                dep,
                "No headers from this dependency are used",
                ConfidenceLevel::HIGH
            });
        } else {
            LOG_DEBUG("Dependency " + dep + " is needed by " + target_name);
        }
    }

    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        removable_dependencies_cache_[target_name] = removable_deps;
    }
    record_stats();
    return removable_deps;
}

std::string SourceAnalyzer::Trim(const std::string& str) const {
    size_t first = str.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    size_t last = str.find_last_not_of(" \t\r\n");
    return str.substr(first, last - first + 1);
}

std::string SourceAnalyzer::GetFileExtension(const std::string& file_path) const {
    if (file_path.empty()) {
        return "";
    }

    size_t dot_pos = file_path.find_last_of('.');
    if (dot_pos == std::string::npos || dot_pos == file_path.length() - 1) {
        return "";
    }

    std::string ext = file_path.substr(dot_pos);

    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return std::tolower(c);
    });

    return ext;
}

bool SourceAnalyzer::IsSourceFileExtension(const std::string& ext) const {
    static const std::unordered_set<std::string> source_extensions = {
        ".c", ".cc", ".cpp", ".cxx", ".c++",
        ".m", ".mm"
    };
    return source_extensions.find(ext) != source_extensions.end();
}

bool SourceAnalyzer::IsHeaderFileExtension(const std::string& ext) const {
    static const std::unordered_set<std::string> header_extensions = {
        ".h", ".hh", ".hpp", ".hxx", ".h++",
        ".inc", ".inl"
    };
    return header_extensions.find(ext) != header_extensions.end();
}

// Thread safety: acquires analysis_mutex_ internally, but always releases it
// before calling AnalyzeTarget().  This guarantees no nested lock acquisition
// and no deadlock.  Callers must NOT hold analysis_mutex_ when calling this.
void SourceAnalyzer::EnsureTargetAnalyzed(const std::string& target_name) {
    bool should_analyze = false;
    {
        std::unique_lock<std::mutex> lock(analysis_mutex_);
        while (analyzed_targets_.find(target_name) == analyzed_targets_.end()) {
            if (analyzing_targets_.insert(target_name).second) {
                should_analyze = true;
                break;
            }
            analysis_cv_.wait(lock, [&]() {
                return analyzed_targets_.find(target_name) != analyzed_targets_.end() ||
                       analyzing_targets_.find(target_name) == analyzing_targets_.end();
            });
        }
        if (!should_analyze) {
            return;
        }
        // Lock is released here -- AnalyzeTarget() will acquire its own locks.
    }

    try {
        AnalyzeTarget(target_name);
    } catch (...) {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        analyzing_targets_.erase(target_name);
        analysis_cv_.notify_all();
        throw;
    }

    {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        analyzing_targets_.erase(target_name);
    }
    analysis_cv_.notify_all();
}

const std::unordered_set<std::string>& SourceAnalyzer::GetTargetIncludedHeaders(const std::string& target_name) {
    // EnsureTargetAnalyzed acquires/releases analysis_mutex_ internally, safe to call.
    EnsureTargetAnalyzed(target_name);

    std::lock_guard<std::mutex> lock(analysis_mutex_);
    auto it = target_analysis_.find(target_name);
    if (it != target_analysis_.end()) {
        return it->second.included_headers;
    }

    static const std::unordered_set<std::string> empty_set;
    return empty_set;
}

const std::unordered_set<std::string>& SourceAnalyzer::GetTargetProvidedHeaders(const std::string& target_name) {
    // EnsureTargetAnalyzed acquires/releases analysis_mutex_ internally, safe to call.
    EnsureTargetAnalyzed(target_name);

    std::lock_guard<std::mutex> lock(analysis_mutex_);
    auto it = target_analysis_.find(target_name);
    if (it != target_analysis_.end()) {
        return it->second.provided_headers;
    }

    static const std::unordered_set<std::string> empty_set;
    return empty_set;
}

std::vector<std::string> SourceAnalyzer::GetTargetSourceFiles(const std::string& target_name) const {
    std::vector<std::string> paths;
    auto it = targets_.find(target_name);
    if (it != targets_.end()) {
        for (const auto& src : it->second.srcs) {
            std::string ext = GetFileExtension(src);
            if (IsSourceFileExtension(ext)) {
                paths.push_back(src);
            }
        }
    }
    return paths;
}

std::vector<std::string> SourceAnalyzer::GetTargetHeaderFiles(const std::string& target_name) const {
    std::vector<std::string> paths;
    auto it = targets_.find(target_name);
    if (it != targets_.end()) {
        for (const auto& hdr : it->second.hdrs) {
            std::string ext = GetFileExtension(hdr);
            if (IsHeaderFileExtension(ext)) {
                paths.push_back(hdr);
            }
        }
    }
    return paths;
}

// =============================================================================
// 4. Analysis persistence
// =============================================================================

void SourceAnalyzer::WriteString(std::ostream& os, const std::string& s) const {
    uint64_t len = static_cast<uint64_t>(s.size());
    os.write(reinterpret_cast<const char*>(&len), sizeof(len));
    if (len > 0) {
        os.write(s.data(), static_cast<std::streamsize>(len));
    }
}

std::string SourceAnalyzer::ReadString(std::istream& is) const {
    uint64_t len = 0;
    is.read(reinterpret_cast<char*>(&len), sizeof(len));
    if (len == 0 || !is.good()) {
        return "";
    }
    std::string s(len, '\0');
    is.read(&s[0], static_cast<std::streamsize>(len));
    return s;
}

void SourceAnalyzer::WriteStringSet(std::ostream& os, const std::unordered_set<std::string>& set) const {
    uint64_t count = static_cast<uint64_t>(set.size());
    os.write(reinterpret_cast<const char*>(&count), sizeof(count));
    for (const auto& s : set) {
        WriteString(os, s);
    }
}

void SourceAnalyzer::ReadStringSet(std::istream& is, std::unordered_set<std::string>& set) {
    uint64_t count = 0;
    is.read(reinterpret_cast<char*>(&count), sizeof(count));
    set.clear();
    set.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count && is.good(); ++i) {
        set.insert(ReadString(is));
    }
}

void SourceAnalyzer::SaveAnalysisToFile(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs.is_open()) {
        LOG_ERROR("Cannot open file for writing analysis: " + path);
        return;
    }

    // Lock ordering: analysis_mutex_ first, then cache_mutex_ (if both needed).
    // Here we need a consistent snapshot of both mutable state groups.
    std::lock_guard<std::mutex> analysis_lock(analysis_mutex_);
    std::unique_lock<std::shared_mutex> cache_lock(cache_mutex_);

    // Magic number and version
    const char magic[] = "BDCA";  // Bazel Deps Checker Analysis
    uint32_t version = 1;
    ofs.write(magic, 4);
    ofs.write(reinterpret_cast<const char*>(&version), sizeof(version));

    // analyzed_targets_
    {
        uint64_t count = static_cast<uint64_t>(analyzed_targets_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& t : analyzed_targets_) {
            WriteString(ofs, t);
        }
    }

    // target_analysis_
    {
        uint64_t count = static_cast<uint64_t>(target_analysis_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& [name, analysis] : target_analysis_) {
            WriteString(ofs, name);
            WriteStringSet(ofs, analysis.included_headers);
            WriteStringSet(ofs, analysis.included_header_names);
            WriteStringSet(ofs, analysis.provided_headers);
        }
    }

    // parsed_includes_cache_
    {
        uint64_t count = static_cast<uint64_t>(parsed_includes_cache_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& [file_path, includes] : parsed_includes_cache_) {
            WriteString(ofs, file_path);
            WriteStringSet(ofs, includes);
        }
    }

    // recursive_header_includes_cache_
    {
        uint64_t count = static_cast<uint64_t>(recursive_header_includes_cache_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& [header_path, includes] : recursive_header_includes_cache_) {
            WriteString(ofs, header_path);
            WriteStringSet(ofs, includes);
        }
    }

    // dependency_needed_cache_
    {
        uint64_t count = static_cast<uint64_t>(dependency_needed_cache_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& [key, value] : dependency_needed_cache_) {
            WriteString(ofs, key);
            uint8_t val = value ? 1 : 0;
            ofs.write(reinterpret_cast<const char*>(&val), sizeof(val));
        }
    }

    // removable_dependencies_cache_
    {
        uint64_t count = static_cast<uint64_t>(removable_dependencies_cache_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& [target, deps] : removable_dependencies_cache_) {
            WriteString(ofs, target);
            uint64_t dep_count = static_cast<uint64_t>(deps.size());
            ofs.write(reinterpret_cast<const char*>(&dep_count), sizeof(dep_count));
            for (const auto& dep : deps) {
                WriteString(ofs, dep.from_target);
                WriteString(ofs, dep.to_target);
                WriteString(ofs, dep.reason);
                uint32_t conf = static_cast<uint32_t>(dep.confidence);
                ofs.write(reinterpret_cast<const char*>(&conf), sizeof(conf));
            }
        }
    }

    // analysis_timestamps_
    {
        uint64_t count = static_cast<uint64_t>(analysis_timestamps_.size());
        ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
        for (const auto& [target, tp] : analysis_timestamps_) {
            WriteString(ofs, target);
            auto duration = tp.time_since_epoch().count();
            ofs.write(reinterpret_cast<const char*>(&duration), sizeof(duration));
        }
    }

    LOG_INFO("Analysis cache saved to " + path);
}

bool SourceAnalyzer::LoadAnalysisFromFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        LOG_WARN("Cannot open analysis cache file: " + path);
        return false;
    }

    // Read magic and version
    char magic[4] = {};
    ifs.read(magic, 4);
    if (std::string(magic, 4) != "BDCA") {
        LOG_WARN("Invalid analysis cache file format: " + path);
        return false;
    }

    uint32_t version = 0;
    ifs.read(reinterpret_cast<char*>(&version), sizeof(version));
    if (version != 1) {
        LOG_WARN("Unsupported analysis cache version: " + std::to_string(version));
        return false;
    }

    // Lock ordering: analysis_mutex_ first, then cache_mutex_
    std::lock_guard<std::mutex> analysis_lock(analysis_mutex_);
    std::unique_lock<std::shared_mutex> cache_lock(cache_mutex_);

    // analyzed_targets_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        analyzed_targets_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            analyzed_targets_.insert(ReadString(ifs));
        }
    }

    // target_analysis_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        target_analysis_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            std::string name = ReadString(ifs);
            TargetAnalysis analysis;
            ReadStringSet(ifs, analysis.included_headers);
            ReadStringSet(ifs, analysis.included_header_names);
            ReadStringSet(ifs, analysis.provided_headers);
            target_analysis_[std::move(name)] = std::move(analysis);
        }
    }

    // parsed_includes_cache_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        parsed_includes_cache_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            std::string file_path = ReadString(ifs);
            std::unordered_set<std::string> includes;
            ReadStringSet(ifs, includes);
            parsed_includes_cache_[std::move(file_path)] = std::move(includes);
        }
    }

    // recursive_header_includes_cache_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        recursive_header_includes_cache_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            std::string header_path = ReadString(ifs);
            std::unordered_set<std::string> includes;
            ReadStringSet(ifs, includes);
            recursive_header_includes_cache_[std::move(header_path)] = std::move(includes);
        }
    }

    // dependency_needed_cache_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        dependency_needed_cache_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            std::string key = ReadString(ifs);
            uint8_t val = 0;
            ifs.read(reinterpret_cast<char*>(&val), sizeof(val));
            dependency_needed_cache_[std::move(key)] = (val != 0);
        }
    }

    // removable_dependencies_cache_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        removable_dependencies_cache_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            std::string target = ReadString(ifs);
            uint64_t dep_count = 0;
            ifs.read(reinterpret_cast<char*>(&dep_count), sizeof(dep_count));
            std::vector<RemovableDependency> deps;
            deps.reserve(static_cast<size_t>(dep_count));
            for (uint64_t j = 0; j < dep_count && ifs.good(); ++j) {
                RemovableDependency dep;
                dep.from_target = ReadString(ifs);
                dep.to_target = ReadString(ifs);
                dep.reason = ReadString(ifs);
                uint32_t conf = 0;
                ifs.read(reinterpret_cast<char*>(&conf), sizeof(conf));
                dep.confidence = static_cast<ConfidenceLevel>(conf);
                deps.push_back(std::move(dep));
            }
            removable_dependencies_cache_[std::move(target)] = std::move(deps);
        }
    }

    // analysis_timestamps_
    {
        uint64_t count = 0;
        ifs.read(reinterpret_cast<char*>(&count), sizeof(count));
        analysis_timestamps_.clear();
        for (uint64_t i = 0; i < count && ifs.good(); ++i) {
            std::string target = ReadString(ifs);
            auto duration = std::chrono::system_clock::duration::rep{0};
            ifs.read(reinterpret_cast<char*>(&duration), sizeof(duration));
            analysis_timestamps_[std::move(target)] =
                std::chrono::system_clock::time_point(
                    std::chrono::system_clock::duration(duration));
        }
    }

    if (!ifs.good()) {
        LOG_WARN("Error reading analysis cache file: " + path);
        return false;
    }

    LOG_INFO("Analysis cache loaded from " + path + " (" +
             std::to_string(target_analysis_.size()) + " targets)");
    return true;
}

// =============================================================================
// 5. Code metric collection
// =============================================================================

bool SourceAnalyzer::CollectFileMetrics(const std::string& resolved_path,
                                        size_t& out_line_count,
                                        std::unordered_set<std::string>& out_includes) {
    if (resolved_path.empty()) {
        return false;
    }

    std::ifstream file(resolved_path);
    if (!file.is_open()) {
        return false;
    }

    size_t lines = 0;
    std::unordered_set<std::string> includes;
    std::string line;
    while (std::getline(file, line)) {
        ++lines;
        ExtractIncludesFromLine(line, includes);
    }

    out_line_count = lines;
    out_includes = std::move(includes);
    return true;
}

TargetMetrics SourceAnalyzer::GetTargetMetrics(const std::string& target_name) {
    EnsureTargetAnalyzed(target_name);

    TargetMetrics metrics{};

    auto target_it = targets_.find(target_name);
    if (target_it == targets_.end()) {
        return metrics;
    }

    const auto& target = target_it->second;
    std::unordered_set<std::string> all_direct_includes;
    size_t total_lines = 0;

    auto process_file = [&](const std::string& file_ref) {
        std::string resolved = ResolveWorkspacePath(file_ref);
        if (resolved.empty()) {
            resolved = file_ref;
        }
        size_t file_lines = 0;
        std::unordered_set<std::string> file_includes;
        if (CollectFileMetrics(resolved, file_lines, file_includes)) {
            total_lines += file_lines;
            all_direct_includes.insert(file_includes.begin(), file_includes.end());
        }
    };

    for (const auto& hdr : target.hdrs) {
        process_file(hdr);
    }
    for (const auto& src : target.srcs) {
        process_file(src);
    }

    metrics.line_count = total_lines;
    metrics.include_count = all_direct_includes.size();
    metrics.unique_include_count = all_direct_includes.size();

    // Get transitive includes from the analysis
    {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        auto analysis_it = target_analysis_.find(target_name);
        if (analysis_it != target_analysis_.end()) {
            metrics.transitive_include_count = analysis_it->second.included_headers.size();
        }
    }

    // Find heavily-included headers: headers from provided_header_to_targets_
    // that are used by many targets and are included by this target
    {
        std::lock_guard<std::mutex> lock(analysis_mutex_);
        auto analysis_it = target_analysis_.find(target_name);
        if (analysis_it != target_analysis_.end()) {
            // Count how many targets include each header this target uses
            std::vector<std::pair<std::string, size_t>> header_usage;
            for (const auto& header_name : analysis_it->second.included_header_names) {
                auto prov_it = provided_header_to_targets_.find(header_name);
                if (prov_it != provided_header_to_targets_.end()) {
                    header_usage.emplace_back(header_name, prov_it->second.size());
                }
            }
            // Sort by usage count descending, take top entries
            std::sort(header_usage.begin(), header_usage.end(),
                      [](const auto& a, const auto& b) { return a.second > b.second; });

            const size_t kMaxHeavyHeaders = 10;
            for (size_t i = 0; i < std::min(kMaxHeavyHeaders, header_usage.size()); ++i) {
                metrics.heavily_included_headers.push_back(header_usage[i].first);
            }
        }
    }

    return metrics;
}

// =============================================================================
// 6. IWYU (Include What You Use) suggestions
// =============================================================================

std::vector<std::string> SourceAnalyzer::GetIWYUSuggestions(const std::string& target_name) const {
    std::vector<std::string> suggestions;

    auto target_it = targets_.find(target_name);
    if (target_it == targets_.end()) {
        return suggestions;
    }

    const auto& target = target_it->second;

    // Get all headers that this target's dependencies provide
    std::unordered_set<std::string> available_headers_from_deps;
    for (const auto& dep : target.deps) {
        auto dep_it = targets_.find(dep);
        if (dep_it == targets_.end()) continue;
        for (const auto& hdr : dep_it->second.hdrs) {
            available_headers_from_deps.insert(GetFileName(hdr));
        }
        for (const auto& src : dep_it->second.srcs) {
            std::string ext = GetFileExtension(src);
            if (IsHeaderFileExtension(ext)) {
                available_headers_from_deps.insert(GetFileName(src));
            }
        }
    }

    // Check which included headers could be replaced with forward declarations
    // Heuristic: a header can potentially be forward-declared if:
    // 1. It provides a class/struct type (detected by naming convention)
    // 2. It is included but only pointers/references to the type are used,
    //    not the full type definition.
    // Since full semantic analysis is not feasible here, we use a simpler
    // heuristic: headers that are only included transitively (through other
    // headers) and not used directly in source files.

    std::unordered_set<std::string> direct_includes;
    for (const auto& src : target.srcs) {
        std::string ext = GetFileExtension(src);
        if (IsSourceFileExtension(ext) || IsHeaderFileExtension(ext)) {
            std::string resolved = ResolveWorkspacePath(src);
            if (resolved.empty()) resolved = src;
            std::ifstream file(resolved);
            if (!file.is_open()) continue;
            std::string line;
            while (std::getline(file, line)) {
                std::unordered_set<std::string> line_includes;
                ExtractIncludesFromLine(line, line_includes);
                for (const auto& inc : line_includes) {
                    direct_includes.insert(GetFileName(inc));
                }
            }
        }
    }

    // Headers included transitively but not directly
    std::lock_guard<std::mutex> lock(analysis_mutex_);
    auto analysis_it = target_analysis_.find(target_name);
    if (analysis_it == target_analysis_.end()) {
        return suggestions;
    }

    const auto& included_headers = analysis_it->second.included_header_names;
    for (const auto& header : included_headers) {
        // If this header was not directly included in any source file,
        // it is likely pulled in transitively
        if (direct_includes.find(header) == direct_includes.end()) {
            // Check if it's a dependency-provided header
            if (available_headers_from_deps.find(header) != available_headers_from_deps.end()) {
                suggestions.push_back(
                    "Consider adding direct #include for \"" + header +
                    "\" if needed, or removing the dependency that pulls it transitively.");
            }
        }
    }

    // Suggest forward declarations for headers that provide common types
    // but are only used indirectly
    for (const auto& header : included_headers) {
        // Skip system headers
        if (header.find('/') != std::string::npos &&
            kSystemIncludePrefixes.count(header.substr(0, header.find('/')))) {
            continue;
        }
        // Simple heuristic: if a header name matches a common pattern (e.g., foo.h)
        // and it's only used through transitive includes, suggest forward declaration
        std::string base_name = header;
        auto dot_pos = base_name.find_last_of('.');
        if (dot_pos != std::string::npos) {
            base_name = base_name.substr(0, dot_pos);
        }
        // Convert snake_case or camelCase to a class name guess
        if (!base_name.empty()) {
            // Check if this header's type could be forward-declared
            // by looking at whether it only appears in header files (not source files)
            bool in_source = false;
            for (const auto& src : target.srcs) {
                std::string ext = GetFileExtension(src);
                if (IsSourceFileExtension(ext)) {
                    std::string resolved = ResolveWorkspacePath(src);
                    if (resolved.empty()) resolved = src;
                    std::ifstream file(resolved);
                    if (!file.is_open()) continue;
                    std::string line;
                    while (std::getline(file, line)) {
                        if (line.find(header) != std::string::npos) {
                            in_source = true;
                            break;
                        }
                    }
                }
                if (in_source) break;
            }

            if (!in_source && direct_includes.find(header) != direct_includes.end()) {
                // This header is directly included but only in other headers,
                // potentially forward-declarable
                std::string class_name = base_name;
                // Convert first char to uppercase for class name suggestion
                if (!class_name.empty()) {
                    class_name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(class_name[0])));
                }
                suggestions.push_back(
                    "Consider forward-declaring class " + class_name +
                    " instead of including \"" + header +
                    "\" in header files where only pointers/references are used.");
            }
        }
    }

    return suggestions;
}

// =============================================================================
// Cache management
// =============================================================================

void SourceAnalyzer::ClearCache() {
    // Lock ordering: analysis_mutex_ first, then cache_mutex_
    std::lock_guard<std::mutex> analysis_lock(analysis_mutex_);
    std::unique_lock<std::shared_mutex> cache_lock(cache_mutex_);
    target_analysis_.clear();
    analyzed_targets_.clear();
    analyzing_targets_.clear();
    header_path_cache_.clear();
    resolved_path_cache_.clear();
    parsed_includes_cache_.clear();
    warned_unreadable_files_.clear();
    recursive_header_includes_cache_.clear();
    dependency_needed_cache_.clear();
    removable_dependencies_cache_.clear();
    analysis_timestamps_.clear();
    analysis_cv_.notify_all();
}

void SourceAnalyzer::ClearTargetCache(const std::string& target_name) {
    // Lock ordering: analysis_mutex_ first, then cache_mutex_
    std::lock_guard<std::mutex> analysis_lock(analysis_mutex_);
    std::unique_lock<std::shared_mutex> cache_lock(cache_mutex_);
    target_analysis_.erase(target_name);
    analyzed_targets_.erase(target_name);
    analyzing_targets_.erase(target_name);
    removable_dependencies_cache_.erase(target_name);
    analysis_timestamps_.erase(target_name);

    const std::string target_prefix = target_name + '\n';
    for (auto it = dependency_needed_cache_.begin(); it != dependency_needed_cache_.end();) {
        if (it->first.rfind(target_prefix, 0) == 0) {
            it = dependency_needed_cache_.erase(it);
        } else {
            ++it;
        }
    }
    analysis_cv_.notify_all();
}

SourceAnalyzer::RuntimeStats SourceAnalyzer::GetRuntimeStats() const {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    return runtime_stats_;
}

void SourceAnalyzer::ResetRuntimeStats() {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    runtime_stats_ = RuntimeStats{};
}
