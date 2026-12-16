#include "CommandLine.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

// Version metadata
constexpr const char* kVersion = "1.0.0";
constexpr const char* kBuildDate = __DATE__;
constexpr const char* kBuildTime = __TIME__;

namespace {

bool IsBazelWorkspace(const fs::path& workspace_path) {
    return fs::exists(workspace_path / "WORKSPACE") ||
           fs::exists(workspace_path / "WORKSPACE.bazel") ||
           fs::exists(workspace_path / "MODULE.bazel");
}

bool CommandExists(const std::string& cmd) {
    std::string which_cmd = "which " + cmd + " >/dev/null 2>&1";
    return std::system(which_cmd.c_str()) == 0;
}

bool IsValidTargetScope(const std::string& scope) {
    // Must start with //
    if (scope.size() < 2 || scope[0] != '/' || scope[1] != '/') {
        return false;
    }
    // Valid patterns:
    //   //...            (all)
    //   //path/...       (all under path)
    //   //path:target    (specific target)
    //   //path:all       (all targets in path)
    std::string rest = scope.substr(2);
    if (rest == "...") return true;
    // Must contain either /... or :target
    if (rest.find("/...") != std::string::npos) return true;
    if (rest.find(':') != std::string::npos) return true;
    // Plain package path like //foo/bar is also acceptable
    if (!rest.empty() && rest.find_first_of(" \t") == std::string::npos) return true;
    return false;
}

std::string ModeToString(ExecuteFunction fn) {
    switch (fn) {
        case ExecuteFunction::UNUSED_DEPENDENCY_CHECK:
            return "Unused dependency check";
        case ExecuteFunction::CYCLIC_DEPENDENCY_DETECTION:
            return "Cyclic dependency detection";
        case ExecuteFunction::BUILD_TIME_ANALYZE:
            return "Build time analysis";
    }
    return "Unknown";
}

std::string FormatToString(OutputFormat fmt) {
    switch (fmt) {
        case OutputFormat::CONSOLE:  return "console";
        case OutputFormat::MARKDOWN: return "markdown";
        case OutputFormat::JSON:     return "json";
        case OutputFormat::HTML:     return "html";
        case OutputFormat::DOT:      return "dot";
        case OutputFormat::CSV:      return "csv";
        case OutputFormat::SARIF:    return "sarif";
    }
    return "unknown";
}

}  // namespace

// ---------------------------------------------------------------------------
// Parse
// ---------------------------------------------------------------------------

CommandLineArgs CommandLineArgs::Parse(int argc, char* argv[]) {
    CommandLineArgs args;

    // First pass: check for --config and --completion early
    std::string explicit_config;
    std::string completion_shell;
    bool has_config = false;

    for (int i = 1; i < argc; ++i) {
        std::string opt = argv[i];
        if (opt == "--config" || opt == "-c") {
            if (i + 1 < argc) {
                explicit_config = argv[i + 1];
                has_config = true;
            }
        } else if (opt == "--completion") {
            if (i + 1 < argc) {
                completion_shell = argv[i + 1];
            } else {
                throw std::invalid_argument("Missing value for option: --completion (bash|zsh|fish)");
            }
        }
    }

    // Handle --completion before anything else
    if (!completion_shell.empty()) {
        throw CompletionRequested(completion_shell);
    }

    // Load config file values (auto or explicit)
    if (has_config) {
        args = LoadFromConfig(explicit_config);
        args.config_path = explicit_config;
    } else {
        // Try auto-loading from workspace or cwd
        std::string auto_config = FindAutoConfig();
        if (!auto_config.empty()) {
            args = LoadFromConfig(auto_config);
            args.config_path = auto_config;
        }
    }

    // Second pass: CLI args override config
    for (int index = 1; index < argc; ++index) {
        const std::string option = argv[index];

        if (option == "--workspace" || option == "-w") {
            args.workspace_path = RequireValue(argc, argv, index, option);
        } else if (option == "--unused" || option == "-u") {
            args.execute_function = ExecuteFunction::UNUSED_DEPENDENCY_CHECK;
        } else if (option == "--time" || option == "-T") {
            args.execute_function = ExecuteFunction::BUILD_TIME_ANALYZE;
        } else if (option == "--bazel_path" || option == "-b") {
            args.bazel_binary = RequireValue(argc, argv, index, option);
        } else if (option == "--target") {
            args.target_scope = RequireValue(argc, argv, index, option);
        } else if (option == "--exclude" || option == "-e") {
            args.exclude_patterns.push_back(RequireValue(argc, argv, index, option));
        } else if (option == "--max-depth") {
            const std::string depth_str = RequireValue(argc, argv, index, option);
            try {
                args.max_depth = std::stoi(depth_str);
            } catch (const std::exception&) {
                throw std::invalid_argument("Invalid max-depth: " + depth_str);
            }
            if (args.max_depth < -1) {
                throw std::invalid_argument("max-depth must be >= -1");
            }
        } else if (option == "--output" || option == "-o") {
            args.output_path = RequireValue(argc, argv, index, option);
        } else if (option == "--format" || option == "-f") {
            args.output_format = ParseOutputFormat(RequireValue(argc, argv, index, option));
        } else if (option == "--port") {
            args.SetPort(RequireValue(argc, argv, index, option));
        } else if (option == "--verbose" || option == "-v") {
            args.verbose = true;
        } else if (option == "--quiet" || option == "-q") {
            args.quiet = true;
        } else if (option == "--ui") {
            args.ui_mode = true;
        } else if (option == "--tests" || option == "-t") {
            args.include_tests = true;
        } else if (option == "--dry-run") {
            args.dry_run = true;
        } else if (option == "--version" || option == "-V") {
            throw VersionRequested{};
        } else if (option == "--config" || option == "-c") {
            // Already handled in first pass; skip the value
            ++index;
        } else if (option == "--completion") {
            // Already handled; skip the value
            ++index;
        } else if (option == "--retry-count") {
            const std::string val = RequireValue(argc, argv, index, option);
            try {
                args.retry_count = std::stoi(val);
            } catch (const std::exception&) {
                throw std::invalid_argument("Invalid retry-count: " + val);
            }
            if (args.retry_count < 0) {
                throw std::invalid_argument("retry-count must be >= 0");
            }
        } else if (option == "--cache-dir") {
            args.cache_dir = RequireValue(argc, argv, index, option);
        } else if (option == "--log-level") {
            args.log_level = RequireValue(argc, argv, index, option);
        } else if (option == "--help" || option == "-h") {
            throw HelpRequested{};
        } else {
            throw std::invalid_argument("Unknown option: " + option);
        }
    }

    // Handle dry-run: print info and exit
    if (args.dry_run) {
        args.PrintDryRunInfo(std::cout);
        throw DryRunRequested{};
    }

    args.Validate();
    return args;
}

// ---------------------------------------------------------------------------
// PrintVersion
// ---------------------------------------------------------------------------

void CommandLineArgs::PrintVersion(std::ostream& os) {
    os << "bazel-deps-checker " << kVersion << "\n";
    os << "Build: " << kBuildDate << " " << kBuildTime << "\n";
}

// ---------------------------------------------------------------------------
// PrintCompletion
// ---------------------------------------------------------------------------

void CommandLineArgs::PrintCompletion(std::ostream& os, const std::string& shell) {
    if (shell == "bash") {
        os << R"(# Bash completion for bazel-deps-checker
_bazel_deps_checker_completions() {
    local cur prev opts
    COMPREPLY=()
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD-1]}"

    opts="-w --workspace -b --bazel_path --target -e --exclude --max-depth \
-u --unused -t --tests -T --time -o --output -f --format --ui --port \
-v --verbose -q --quiet -h --help -V --version --config -c --dry-run \
--completion --retry-count --cache-dir --log-level"

    # Options that require a value
    case "${prev}" in
        -w|--workspace)
            COMPREPLY=($(compgen -d -- "${cur}"))
            return 0
            ;;
        -b|--bazel_path)
            COMPREPLY=($(compgen -c -- "${cur}"))
            return 0
            ;;
        -f|--format)
            COMPREPLY=($(compgen -W "console markdown json html dot csv" -- "${cur}"))
            return 0
            ;;
        --log-level)
            COMPREPLY=($(compgen -W "DEBUG INFO WARN ERROR" -- "${cur}"))
            return 0
            ;;
        --completion)
            COMPREPLY=($(compgen -W "bash zsh fish" -- "${cur}"))
            return 0
            ;;
        -c|--config|-o|--output|--cache-dir)
            COMPREPLY=($(compgen -f -- "${cur}"))
            return 0
            ;;
    esac

    COMPREPLY=($(compgen -W "${opts}" -- "${cur}"))
    return 0
}
complete -F _bazel_deps_checker_completions bazel-deps-checker
)";
    } else if (shell == "zsh") {
        os << R"(#compdef bazel-deps-checker
# Zsh completion for bazel-deps-checker

_bazel_deps_checker() {
    local -a commands opts
    opts=(
        {-w,--workspace}'[Bazel workspace path]:path:_directories'
        {-b,--bazel_path}'[Bazel executable path]:path:_command_names'
        '--target[Bazel target/package scope]:scope:'
        {-e,--exclude}'[Exclude target patterns]:pattern:'
        '--max-depth[Maximum dependency depth]:depth:'
        {-u,--unused}'[Analyze unused dependencies]'
        {-t,--tests}'[Include test targets]'
        {-T,--time}'[Analyze build time]'
        {-o,--output}'[Output file path]:file:_files'
        {-f,--format}'[Output format]:format:(console markdown json html dot csv)'
        '--ui[Start local web UI server]'
        '--port[Web UI port]:port:'
        {-v,--verbose}'[Enable verbose logging]'
        {-q,--quiet}'[Quiet mode]'
        {-h,--help}'[Show help]'
        {-V,--version}'[Show version]'
        {-c,--config}'[Config file path]:file:_files'
        '--dry-run[Show what would be analyzed]'
        '--completion[Generate shell completion]:shell:(bash zsh fish)'
        '--retry-count[Retry count for bazel queries]:count:'
        '--cache-dir[Cache directory]:dir:_directories'
        '--log-level[Log level]:level:(DEBUG INFO WARN ERROR)'
    )

    _arguments -s -S : $opts
}

_bazel_deps_checker "$@"
)";
    } else if (shell == "fish") {
        os << R"(# Fish completion for bazel-deps-checker

complete -c bazel-deps-checker -s w -l workspace -d 'Bazel workspace path' -r
complete -c bazel-deps-checker -s b -l bazel_path -d 'Bazel executable path' -r
complete -c bazel-deps-checker -l target -d 'Bazel target/package scope' -r
complete -c bazel-deps-checker -s e -l exclude -d 'Exclude target patterns' -r
complete -c bazel-deps-checker -l max-depth -d 'Maximum dependency depth' -r
complete -c bazel-deps-checker -s u -l unused -d 'Analyze unused dependencies'
complete -c bazel-deps-checker -s t -l tests -d 'Include test targets'
complete -c bazel-deps-checker -s T -l time -d 'Analyze build time'
complete -c bazel-deps-checker -s o -l output -d 'Output file path' -r
complete -c bazel-deps-checker -s f -l format -d 'Output format' -r -a 'console markdown json html dot csv'
complete -c bazel-deps-checker -l ui -d 'Start local web UI server'
complete -c bazel-deps-checker -l port -d 'Web UI port' -r
complete -c bazel-deps-checker -s v -l verbose -d 'Enable verbose logging'
complete -c bazel-deps-checker -s q -l quiet -d 'Quiet mode'
complete -c bazel-deps-checker -s h -l help -d 'Show help'
complete -c bazel-deps-checker -s V -l version -d 'Show version'
complete -c bazel-deps-checker -s c -l config -d 'Config file path' -r
complete -c bazel-deps-checker -l dry-run -d 'Show what would be analyzed'
complete -c bazel-deps-checker -l completion -d 'Shell completion' -r -a 'bash zsh fish'
complete -c bazel-deps-checker -l retry-count -d 'Retry count for bazel queries' -r
complete -c bazel-deps-checker -l cache-dir -d 'Cache directory' -r
complete -c bazel-deps-checker -l log-level -d 'Log level' -r -a 'DEBUG INFO WARN ERROR'
)";
    } else {
        throw std::invalid_argument(
            "Unknown shell for completion: " + shell + ". Supported: bash, zsh, fish");
    }
}

// ---------------------------------------------------------------------------
// LoadFromConfig
// ---------------------------------------------------------------------------

CommandLineArgs CommandLineArgs::LoadFromConfig(const std::string& config_path) {
    if (!fs::exists(config_path)) {
        throw std::invalid_argument(
            "Config file not found: " + config_path +
            ". Create a .bazel-analyzer.json file or use --config <path>.");
    }

    std::ifstream ifs(config_path);
    if (!ifs.is_open()) {
        throw std::invalid_argument("Cannot open config file: " + config_path);
    }

    std::stringstream buf;
    buf << ifs.rdbuf();
    std::string json = buf.str();

    CommandLineArgs args;

    std::string val;

    val = ExtractJsonString(json, "workspace_path");
    if (!val.empty()) args.workspace_path = val;

    val = ExtractJsonString(json, "bazel_binary");
    if (!val.empty()) args.bazel_binary = val;

    val = ExtractJsonString(json, "target_scope");
    if (!val.empty()) args.target_scope = val;

    auto patterns = ExtractJsonArray(json, "exclude_patterns");
    if (!patterns.empty()) args.exclude_patterns = patterns;

    val = ExtractJsonString(json, "output_format");
    if (!val.empty()) args.output_format = ParseOutputFormat(val);

    val = ExtractJsonString(json, "cache_dir");
    if (!val.empty()) args.cache_dir = val;

    val = ExtractJsonString(json, "log_level");
    if (!val.empty()) args.log_level = val;

    int ival = ExtractJsonInt(json, "port");
    if (ival != 0) args.port = ival;

    ival = ExtractJsonInt(json, "max_depth");
    if (ival != 0) args.max_depth = ival;

    ival = ExtractJsonInt(json, "retry_count");
    if (ival != 0) args.retry_count = ival;

    args.include_tests = ExtractJsonBool(json, "include_tests");

    return args;
}

// ---------------------------------------------------------------------------
// FindAutoConfig
// ---------------------------------------------------------------------------

std::string CommandLineArgs::FindAutoConfig() {
    // 1. Check current working directory
    fs::path cwd = fs::current_path();
    fs::path candidate = cwd / ".bazel-analyzer.json";
    if (fs::exists(candidate)) {
        return candidate.string();
    }

    // 2. Walk up looking for workspace root with config
    fs::path dir = cwd;
    for (int i = 0; i < 20; ++i) {
        fs::path config_file = dir / ".bazel-analyzer.json";
        if (fs::exists(config_file)) {
            return config_file.string();
        }
        // Stop at workspace root boundary
        if (IsBazelWorkspace(dir)) {
            break;
        }
        auto parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }

    return {};
}

// ---------------------------------------------------------------------------
// PrintDryRunInfo
// ---------------------------------------------------------------------------

void CommandLineArgs::PrintDryRunInfo(std::ostream& os) const {
    os << "=== Dry Run ===\n";

    os << "Workspace:     ";
    if (workspace_path.empty()) {
        os << "(not specified)";
    } else {
        os << workspace_path;
    }
    os << "\n";

    os << "Target scope:  " << target_scope << "\n";

    os << "Exclude patterns:\n";
    if (exclude_patterns.empty()) {
        os << "  (none)\n";
    } else {
        for (const auto& p : exclude_patterns) {
            os << "  - " << p << "\n";
        }
    }

    os << "Analysis mode: " << ModeToString(execute_function) << "\n";
    os << "Output format: " << FormatToString(output_format) << "\n";
    os << "Include tests: " << (include_tests ? "yes" : "no") << "\n";
    os << "Max depth:     " << (max_depth < 0 ? "unlimited" : std::to_string(max_depth)) << "\n";
    os << "Bazel binary:  " << bazel_binary << "\n";

    // Estimate targets
    if (!workspace_path.empty() && fs::exists(workspace_path)) {
        // Rough heuristic: count BUILD files
        size_t build_files = 0;
        try {
            for (const auto& entry : fs::recursive_directory_iterator(
                     workspace_path,
                     fs::directory_options::skip_permission_denied)) {
                if (entry.is_regular_file()) {
                    std::string name = entry.path().filename().string();
                    if (name == "BUILD" || name == "BUILD.bazel") {
                        ++build_files;
                    }
                }
            }
        } catch (...) {
            // Ignore filesystem errors during estimation
        }
        os << "Est. targets:  ~" << build_files << " (based on BUILD file count)\n";
    } else {
        os << "Est. targets:  (cannot estimate -- workspace not found)\n";
    }

    if (!config_path.empty()) {
        os << "Config file:   " << config_path << "\n";
    }

    os << "================\n";
    os << "No analysis was performed (dry-run mode).\n";
}

// ---------------------------------------------------------------------------
// PrintHelp
// ---------------------------------------------------------------------------

void CommandLineArgs::PrintHelp(std::ostream& os) {
    os << "Bazel Dependency Analyzer\n";
    os << "Default to cyclic dependency detection when no analysis mode is selected.\n";
    os << "Usage: bazel-deps-checker [OPTIONS]\n\n";
    os << "Options:\n";
    os << "  -w, --workspace PATH      Bazel workspace path (required unless --ui)\n";
    os << "  -b, --bazel_path PATH     Bazel executable path (default: bazel)\n";
    os << "      --target SCOPE        Bazel target/package scope (default: //...)\n";
    os << "  -e, --exclude PATTERN     Exclude target pattern (may be repeated)\n";
    os << "      --max-depth DEPTH     Maximum dependency depth (-1 = unlimited)\n";
    os << "  -u, --unused              Analyze unused dependencies\n";
    os << "  -t, --tests               Include test targets in analysis\n";
    os << "  -T, --time                Analyze build time\n";
    os << "  -o, --output FILE         Output file path\n";
    os << "  -f, --format FORMAT       Output format: console, markdown, json, html, dot, csv\n";
    os << "      --ui                  Start local web UI server\n";
    os << "      --port PORT           Web UI port (default: 8080)\n";
    os << "  -c, --config PATH         Path to config file (default: auto-detect .bazel-analyzer.json)\n";
    os << "      --cache-dir DIR       Cache directory (default: .bazel-analyzer/cache)\n";
    os << "      --retry-count N       Retry count for bazel queries (default: 3)\n";
    os << "      --log-level LEVEL     Log level: DEBUG, INFO, WARN, ERROR (default: WARN)\n";
    os << "      --dry-run             Show what would be analyzed without running\n";
    os << "      --completion SHELL    Generate shell completion (bash|zsh|fish)\n";
    os << "  -v, --verbose             Enable verbose logging\n";
    os << "  -q, --quiet               Quiet mode (errors and results only)\n";
    os << "  -V, --version             Show version\n";
    os << "  -h, --help                Show this help message\n";
    os << "\nConfig file (.bazel-analyzer.json):\n";
    os << "  Automatically loaded from workspace root. CLI args override config values.\n";
    os << "\nExamples:\n";
    os << "  bazel-deps-checker -w /path/to/workspace\n";
    os << "  bazel-deps-checker -w . --unused -f json -o unused.json\n";
    os << "  bazel-deps-checker -w . --target //foo/bar:all --unused\n";
    os << "  bazel-deps-checker -w . -t -f markdown -o report.md\n";
    os << "  bazel-deps-checker -w . -T -f json -o build-time.json\n";
    os << "  bazel-deps-checker --ui --port 8080\n";
    os << "  bazel-deps-checker -w . --ui\n";
    os << "  bazel-deps-checker -w . --exclude '//third_party/...' --exclude '//vendor/...'\n";
    os << "  bazel-deps-checker -w . --dry-run\n";
    os << "  bazel-deps-checker --completion bash > /etc/bash_completion.d/bazel-deps-checker\n";
}

// ---------------------------------------------------------------------------
// ParseOutputFormat
// ---------------------------------------------------------------------------

OutputFormat CommandLineArgs::ParseOutputFormat(const std::string& format_str) {
    if (format_str == "console" || format_str == "text") {
        return OutputFormat::CONSOLE;
    }
    if (format_str == "markdown" || format_str == "md") {
        return OutputFormat::MARKDOWN;
    }
    if (format_str == "json") {
        return OutputFormat::JSON;
    }
    if (format_str == "html") {
        return OutputFormat::HTML;
    }
    if (format_str == "dot" || format_str == "graphviz") {
        return OutputFormat::DOT;
    }
    if (format_str == "csv") {
        return OutputFormat::CSV;
    }
    if (format_str == "sarif") {
        return OutputFormat::SARIF;
    }

    throw std::invalid_argument(
        "Unknown output format: '" + format_str +
        "'. Valid formats: console, markdown, json, html, dot, csv, sarif");
}

// ---------------------------------------------------------------------------
// RequireValue
// ---------------------------------------------------------------------------

std::string CommandLineArgs::RequireValue(int argc, char* argv[], int& index, const std::string& option) {
    if (index + 1 >= argc) {
        throw std::invalid_argument("Missing value for option: " + option);
    }

    ++index;
    return argv[index];
}

// ---------------------------------------------------------------------------
// SetPort
// ---------------------------------------------------------------------------

void CommandLineArgs::SetPort(const std::string& port_str) {
    try {
        port = std::stoi(port_str);
    } catch (const std::exception&) {
        throw std::invalid_argument("Invalid port: " + port_str);
    }

    if (port <= 0 || port > 65535) {
        throw std::invalid_argument("Port must be between 1 and 65535");
    }
}

// ---------------------------------------------------------------------------
// Validate - with improved, actionable error messages
// ---------------------------------------------------------------------------

void CommandLineArgs::Validate() const {
    if (workspace_path.empty()) {
        if (ui_mode) {
            return;
        }
        throw std::invalid_argument(
            "Workspace path is required. Use --workspace <path> to specify the Bazel workspace.");
    }

    const fs::path workspace(workspace_path);
    if (!fs::exists(workspace)) {
        throw std::invalid_argument(
            "Workspace '" + workspace_path +
            "' does not exist. Use --workspace to specify the correct path.");
    }

    if (!fs::is_directory(workspace)) {
        throw std::invalid_argument(
            "Workspace '" + workspace_path +
            "' is not a directory. Use --workspace to specify a valid directory.");
    }

    if (!IsBazelWorkspace(workspace)) {
        throw std::invalid_argument(
            "The specified path '" + workspace_path +
            "' is not a valid Bazel workspace (no WORKSPACE, WORKSPACE.bazel, or MODULE.bazel found). "
            "Use --workspace to specify the correct path.");
    }

    // Validate bazel binary
    if (!bazel_binary.empty()) {
        // Check if bazel_binary is an absolute or relative path to a file
        fs::path bazel_path(bazel_binary);
        if (bazel_path.is_absolute() || bazel_path.has_parent_path()) {
            if (!fs::exists(bazel_path)) {
                throw std::invalid_argument(
                    "Bazel binary '" + bazel_binary +
                    "' not found. Install Bazel or use --bazel_path to specify the path.");
            }
        } else {
            // Bare command name: check if it's on PATH
            if (!CommandExists(bazel_binary)) {
                throw std::invalid_argument(
                    "Bazel binary '" + bazel_binary +
                    "' not found in PATH. Install Bazel or use --bazel_path to specify the path.");
            }
        }
    }

    // Validate target scope format
    if (!target_scope.empty() && !IsValidTargetScope(target_scope)) {
        throw std::invalid_argument(
            "Target scope '" + target_scope +
            "' is not valid. Use format '//path/...' or '//path:target'.");
    }

    // Validate mode/format combinations
    if (execute_function == ExecuteFunction::BUILD_TIME_ANALYZE &&
        (output_format == OutputFormat::DOT ||
         output_format == OutputFormat::CSV ||
         output_format == OutputFormat::SARIF)) {
        throw std::invalid_argument(
            "Output format is not supported for build-time analysis. "
            "Use console, markdown, json, or html.");
    }

    if (execute_function == ExecuteFunction::CYCLIC_DEPENDENCY_DETECTION &&
        output_format == OutputFormat::CSV) {
        throw std::invalid_argument(
            "Output format 'csv' is not supported for cycle analysis.");
    }
}

// ---------------------------------------------------------------------------
// Minimal JSON helpers (no external JSON library needed)
// ---------------------------------------------------------------------------

std::string CommandLineArgs::TrimJson(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

std::string CommandLineArgs::ExtractJsonString(const std::string& json, const std::string& key) {
    // Look for "key" : "value" or "key" : value
    std::string search = "\"" + key + "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return {};

    // Find colon after key
    size_t colon = json.find(':', pos + search.size());
    if (colon == std::string::npos) return {};

    // Find the value after colon
    size_t val_start = json.find_first_not_of(" \t\r\n", colon + 1);
    if (val_start == std::string::npos) return {};

    if (json[val_start] == '"') {
        // String value
        size_t str_start = val_start + 1;
        size_t str_end = json.find('"', str_start);
        if (str_end == std::string::npos) return {};
        return json.substr(str_start, str_end - str_start);
    }

    // Non-string value: read until comma, closing brace/bracket, or whitespace
    size_t val_end = json.find_first_of(",}]\r\n", val_start);
    if (val_end == std::string::npos) val_end = json.size();
    return TrimJson(json.substr(val_start, val_end - val_start));
}

bool CommandLineArgs::ExtractJsonBool(const std::string& json, const std::string& key) {
    std::string val = ExtractJsonString(json, key);
    return val == "true";
}

int CommandLineArgs::ExtractJsonInt(const std::string& json, const std::string& key) {
    std::string val = ExtractJsonString(json, key);
    if (val.empty()) return 0;
    try {
        return std::stoi(val);
    } catch (...) {
        return 0;
    }
}

std::vector<std::string> CommandLineArgs::ExtractJsonArray(const std::string& json, const std::string& key) {
    std::vector<std::string> result;

    std::string search = "\"" + key + "\"";
    size_t pos = json.find(search);
    if (pos == std::string::npos) return result;

    size_t colon = json.find(':', pos + search.size());
    if (colon == std::string::npos) return result;

    size_t arr_start = json.find('[', colon);
    if (arr_start == std::string::npos) return result;

    size_t arr_end = json.find(']', arr_start);
    if (arr_end == std::string::npos) return result;

    std::string arr_content = json.substr(arr_start + 1, arr_end - arr_start - 1);

    // Parse comma-separated quoted strings
    std::istringstream iss(arr_content);
    std::string token;
    while (std::getline(iss, token, ',')) {
        std::string trimmed = TrimJson(token);
        if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
            result.push_back(trimmed.substr(1, trimmed.size() - 2));
        }
    }

    return result;
}
