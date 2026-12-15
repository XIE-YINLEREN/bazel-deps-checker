#pragma once

#include <exception>
#include <iosfwd>
#include <string>
#include <vector>

#include "struct.h"

class HelpRequested : public std::exception {
public:
    const char* what() const noexcept override {
        return "Help requested";
    }
};

class VersionRequested : public std::exception {
public:
    const char* what() const noexcept override {
        return "Version requested";
    }
};

class CompletionRequested : public std::exception {
public:
    explicit CompletionRequested(std::string shell_name)
        : shell_(std::move(shell_name)) {}

    const std::string& shell() const noexcept { return shell_; }

    const char* what() const noexcept override {
        return "Completion requested";
    }

private:
    std::string shell_;
};

class DryRunRequested : public std::exception {
public:
    const char* what() const noexcept override {
        return "Dry run requested";
    }
};

class CommandLineArgs {
public:
    static CommandLineArgs Parse(int argc, char* argv[]);
    static void PrintHelp(std::ostream& os);
    static void PrintVersion(std::ostream& os);
    static void PrintCompletion(std::ostream& os, const std::string& shell);
    static CommandLineArgs LoadFromConfig(const std::string& config_path);

    std::string workspace_path{};
    std::string output_path{};
    std::string bazel_binary{"bazel"};
    std::string target_scope{"//..."};
    std::vector<std::string> exclude_patterns{};  // Multiple exclude patterns
    std::string config_path{};                     // Explicit config file path
    std::string cache_dir{".bazel-analyzer/cache"};
    std::string log_level{"WARN"};
    OutputFormat output_format{OutputFormat::CONSOLE};
    int port{8080};
    int max_depth{-1};                    // Maximum dependency depth, -1 = unlimited
    int retry_count{3};
    bool verbose{false};
    bool quiet{false};                    // Quiet mode: errors and results only
    bool ui_mode{false};
    bool include_tests{false};
    bool dry_run{false};
    ExecuteFunction execute_function{ExecuteFunction::CYCLIC_DEPENDENCY_DETECTION};

    [[nodiscard]] static OutputFormat ParseOutputFormat(const std::string& format_str);
    [[nodiscard]] static std::string RequireValue(int argc, char* argv[], int& index, const std::string& option);

    void SetPort(const std::string& port_str);
    void Validate() const;

private:
    static std::string FindAutoConfig();
    void ApplyConfig(const CommandLineArgs& config);
    void PrintDryRunInfo(std::ostream& os) const;

    // Config file parsing helpers
    static std::string ExtractJsonString(const std::string& json, const std::string& key);
    static bool ExtractJsonBool(const std::string& json, const std::string& key);
    static int ExtractJsonInt(const std::string& json, const std::string& key);
    static std::vector<std::string> ExtractJsonArray(const std::string& json, const std::string& key);
    static std::string TrimJson(const std::string& s);
};
