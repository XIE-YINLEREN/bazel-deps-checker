#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "cli/CommandLine.h"
#include "struct.h"

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace {

// Build a modifiable C-style argv array from a vector of strings.
// Caller owns the returned memory.
std::vector<char*> MakeArgv(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (auto& s : args) {
        // Allocate mutable copy for each argument
        argv.push_back(strdup(s.c_str()));
    }
    return argv;
}

void FreeArgv(std::vector<char*>& argv) {
    for (auto* p : argv) {
        free(p);
    }
}

// Helper to call Parse with the given positional args (program name is
// automatically prepended).
CommandLineArgs ParseArgs(const std::vector<std::string>& args) {
    std::vector<std::string> all = {"prog"};
    all.insert(all.end(), args.begin(), args.end());
    const bool has_bazel_binary = std::any_of(args.begin(), args.end(), [](const std::string& arg) {
        return arg == "-b" || arg == "--bazel_path";
    });
    if (!has_bazel_binary) {
        // Keep CLI parsing tests runnable on hosts without Bazel installed.
        all.push_back("-b");
        all.push_back("/usr/bin/true");
    }

    auto argv = MakeArgv(all);
    int argc = static_cast<int>(argv.size());
    CommandLineArgs result = CommandLineArgs::Parse(argc, argv.data());
    FreeArgv(argv);
    return result;
}

// Expect that Parse throws std::invalid_argument containing `substr`.
void ExpectThrowsInvalidArg(const std::vector<std::string>& args,
                            const std::string& substr) {
    std::vector<std::string> all = {"prog"};
    all.insert(all.end(), args.begin(), args.end());

    auto argv = MakeArgv(all);
    int argc = static_cast<int>(argv.size());
    EXPECT_THROW(
        {
            try {
                CommandLineArgs::Parse(argc, argv.data());
            } catch (const std::invalid_argument& e) {
                std::string msg = e.what();
                EXPECT_NE(msg.find(substr), std::string::npos)
                    << "Expected substring \"" << substr
                    << "\" in exception message: \"" << msg << "\"";
                throw;
            }
        },
        std::invalid_argument);
    FreeArgv(argv);
}

// Expect that Parse throws HelpRequested.
void ExpectThrowsHelp(const std::vector<std::string>& args) {
    std::vector<std::string> all = {"prog"};
    all.insert(all.end(), args.begin(), args.end());

    auto argv = MakeArgv(all);
    int argc = static_cast<int>(argv.size());
    EXPECT_THROW({ CommandLineArgs::Parse(argc, argv.data()); },
                 HelpRequested);
    FreeArgv(argv);
}

// Helper: create a temporary directory that looks like a Bazel workspace.
// Returns the path. Caller is responsible for cleanup.
std::string CreateTempWorkspace() {
    std::string tmpdir = "/tmp/bazel_deps_test_ws_" + std::to_string(::getpid());
    // Clean up if leftover from previous runs
    std::string rm_cmd = "rm -rf '" + tmpdir + "'";
    (void)system(rm_cmd.c_str());
    std::string mkdir_cmd = "mkdir -p '" + tmpdir + "'";
    (void)system(mkdir_cmd.c_str());
    // Create a WORKSPACE file so IsBazelWorkspace returns true
    std::string touch_cmd = "touch '" + tmpdir + "/WORKSPACE'";
    (void)system(touch_cmd.c_str());
    return tmpdir;
}

void RemoveTempWorkspace(const std::string& path) {
    std::string rm_cmd = "rm -rf '" + path + "'";
    (void)system(rm_cmd.c_str());
}

// Expect that Validate() throws std::invalid_argument containing `substr`.
void ExpectValidateThrowsWithMessage(const CommandLineArgs& args,
                                     const std::string& substr) {
    try {
        args.Validate();
        FAIL() << "Expected Validate() to throw std::invalid_argument containing \""
               << substr << "\"";
    } catch (const std::invalid_argument& e) {
        const std::string msg = e.what();
        EXPECT_NE(msg.find(substr), std::string::npos)
            << "Expected substring \"" << substr
            << "\" in exception message: \"" << msg << "\"";
    }
}

}  // namespace

// ===========================================================================
// Test Suite: ParseWorkspace
// ===========================================================================

TEST(ParseWorkspace, LongFlag_SetsWorkspacePath) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"--workspace", ws});
    EXPECT_EQ(args.workspace_path, ws);
    RemoveTempWorkspace(ws);
}

TEST(ParseWorkspace, ShortFlag_SetsWorkspacePath) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_EQ(args.workspace_path, ws);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseVerbose
// ===========================================================================

TEST(ParseVerbose, LongFlag_SetsVerbose) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--verbose"});
    EXPECT_TRUE(args.verbose);
    RemoveTempWorkspace(ws);
}

TEST(ParseVerbose, ShortFlag_SetsVerbose) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-v"});
    EXPECT_TRUE(args.verbose);
    RemoveTempWorkspace(ws);
}

TEST(ParseVerbose, DefaultIsFalse) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_FALSE(args.verbose);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseQuiet
// ===========================================================================

TEST(ParseQuiet, LongFlag_SetsQuiet) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--quiet"});
    EXPECT_TRUE(args.quiet);
    RemoveTempWorkspace(ws);
}

TEST(ParseQuiet, ShortFlag_SetsQuiet) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-q"});
    EXPECT_TRUE(args.quiet);
    RemoveTempWorkspace(ws);
}

TEST(ParseQuiet, DefaultIsFalse) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_FALSE(args.quiet);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseUnused
// ===========================================================================

TEST(ParseUnused, LongFlag_SetsUnusedFunction) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--unused"});
    EXPECT_EQ(args.execute_function, ExecuteFunction::UNUSED_DEPENDENCY_CHECK);
    RemoveTempWorkspace(ws);
}

TEST(ParseUnused, ShortFlag_SetsUnusedFunction) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-u"});
    EXPECT_EQ(args.execute_function, ExecuteFunction::UNUSED_DEPENDENCY_CHECK);
    RemoveTempWorkspace(ws);
}

TEST(ParseUnused, DefaultIsCyclicDependency) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_EQ(args.execute_function, ExecuteFunction::CYCLIC_DEPENDENCY_DETECTION);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseTime
// ===========================================================================

TEST(ParseTime, LongFlag_SetsBuildTimeFunction) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--time"});
    EXPECT_EQ(args.execute_function, ExecuteFunction::BUILD_TIME_ANALYZE);
    RemoveTempWorkspace(ws);
}

TEST(ParseTime, ShortFlag_SetsBuildTimeFunction) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-T"});
    EXPECT_EQ(args.execute_function, ExecuteFunction::BUILD_TIME_ANALYZE);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseFormat
// ===========================================================================

TEST(ParseFormat, JsonFormat_SetsJson) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--format", "json"});
    EXPECT_EQ(args.output_format, OutputFormat::JSON);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, MarkdownFormat_SetsMarkdown) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--format", "markdown"});
    EXPECT_EQ(args.output_format, OutputFormat::MARKDOWN);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, MdFormat_SetsMarkdown) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--format", "md"});
    EXPECT_EQ(args.output_format, OutputFormat::MARKDOWN);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, ConsoleFormat_SetsConsole) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--format", "console"});
    EXPECT_EQ(args.output_format, OutputFormat::CONSOLE);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, TextFormat_SetsConsole) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--format", "text"});
    EXPECT_EQ(args.output_format, OutputFormat::CONSOLE);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, HtmlFormat_SetsHtml) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--format", "html"});
    EXPECT_EQ(args.output_format, OutputFormat::HTML);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, ShortFlag_SetsFormat) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-f", "json"});
    EXPECT_EQ(args.output_format, OutputFormat::JSON);
    RemoveTempWorkspace(ws);
}

TEST(ParseFormat, DefaultIsConsole) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_EQ(args.output_format, OutputFormat::CONSOLE);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseTarget
// ===========================================================================

TEST(ParseTarget, SetsTargetScope) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--target", "//some/target"});
    EXPECT_EQ(args.target_scope, "//some/target");
    RemoveTempWorkspace(ws);
}

TEST(ParseTarget, DefaultIsAllTargets) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_EQ(args.target_scope, "//...");
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseExclude
// ===========================================================================

TEST(ParseExclude, LongFlag_SetsExcludePattern) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--exclude", "//third_party/..."});
    ASSERT_EQ(args.exclude_patterns.size(), 1u);
    EXPECT_EQ(args.exclude_patterns[0], "//third_party/...");
    RemoveTempWorkspace(ws);
}

TEST(ParseExclude, ShortFlag_SetsExcludePattern) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-e", "//vendor/..."});
    ASSERT_EQ(args.exclude_patterns.size(), 1u);
    EXPECT_EQ(args.exclude_patterns[0], "//vendor/...");
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseRetryCount
// ===========================================================================

TEST(ParseRetryCount, LongFlag_SetsRetryCount) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--retry-count", "5"});
    EXPECT_EQ(args.retry_count, 5);
    RemoveTempWorkspace(ws);
}

TEST(ParseRetryCount, DefaultIsThree) {
    CommandLineArgs args;
    EXPECT_EQ(args.retry_count, 3);
}

// ===========================================================================
// Test Suite: ParseLogLevel
// ===========================================================================

TEST(ParseLogLevel, LongFlag_SetsLogLevel) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--log-level", "debug"});
    EXPECT_EQ(args.log_level, "debug");
    RemoveTempWorkspace(ws);
}

TEST(ParseLogLevel, DefaultIsWarn) {
    CommandLineArgs args;
    EXPECT_EQ(args.log_level, "WARN");
}

// ===========================================================================
// Test Suite: ParseTests
// ===========================================================================

TEST(ParseTests, LongFlag_SetsIncludeTests) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--tests"});
    EXPECT_TRUE(args.include_tests);
    RemoveTempWorkspace(ws);
}

TEST(ParseTests, ShortFlag_SetsIncludeTests) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-t"});
    EXPECT_TRUE(args.include_tests);
    RemoveTempWorkspace(ws);
}

TEST(ParseTests, DefaultIsFalse) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_FALSE(args.include_tests);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseUi
// ===========================================================================

TEST(ParseUi, SetsUiMode) {
    auto args = ParseArgs({"--ui"});
    EXPECT_TRUE(args.ui_mode);
}

TEST(ParseUi, DefaultIsFalse) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws});
    EXPECT_FALSE(args.ui_mode);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParsePort
// ===========================================================================

TEST(ParsePort, SetsPort) {
    auto args = ParseArgs({"--ui", "--port", "9090"});
    EXPECT_EQ(args.port, 9090);
}

TEST(ParsePort, DefaultIs8080) {
    auto args = ParseArgs({"--ui"});
    EXPECT_EQ(args.port, 8080);
}

// ===========================================================================
// Test Suite: ParseOutput
// ===========================================================================

TEST(ParseOutput, SetsOutputPath) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--output", "/tmp/report.json"});
    EXPECT_EQ(args.output_path, "/tmp/report.json");
    RemoveTempWorkspace(ws);
}

TEST(ParseOutput, ShortFlag_SetsOutputPath) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-o", "result.md"});
    EXPECT_EQ(args.output_path, "result.md");
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: ParseBazelPath
// ===========================================================================

TEST(ParseBazelPath, SetsBazelBinary) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "--bazel_path", "/usr/bin/true"});
    EXPECT_EQ(args.bazel_binary, "/usr/bin/true");
    RemoveTempWorkspace(ws);
}

TEST(ParseBazelPath, ShortFlag_SetsBazelBinary) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({"-w", ws, "-b", "/bin/echo"});
    EXPECT_EQ(args.bazel_binary, "/bin/echo");
    RemoveTempWorkspace(ws);
}

TEST(ParseBazelPath, DefaultIsBazel) {
    CommandLineArgs args;
    EXPECT_EQ(args.bazel_binary, "bazel");
}

// ===========================================================================
// Test Suite: InvalidOptions (error cases)
// ===========================================================================

TEST(InvalidOptions, UnknownOption_ThrowsInvalidArg) {
    ExpectThrowsInvalidArg({"--nonexistent"}, "Unknown option");
}

TEST(InvalidOptions, InvalidFormat_ThrowsInvalidArg) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--format", "xml"}, "Unknown output format");
    RemoveTempWorkspace(ws);
}

TEST(InvalidOptions, MissingWorkspaceValue_ThrowsInvalidArg) {
    ExpectThrowsInvalidArg({"--workspace"}, "Missing value");
}

TEST(InvalidOptions, MissingFormatValue_ThrowsInvalidArg) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--format"}, "Missing value");
    RemoveTempWorkspace(ws);
}

TEST(InvalidOptions, MissingTargetValue_ThrowsInvalidArg) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--target"}, "Missing value");
    RemoveTempWorkspace(ws);
}

TEST(InvalidOptions, MissingExcludeValue_ThrowsInvalidArg) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--exclude"}, "Missing value");
    RemoveTempWorkspace(ws);
}

TEST(InvalidOptions, MissingPortValue_ThrowsInvalidArg) {
    ExpectThrowsInvalidArg({"--ui", "--port"}, "Missing value");
}

TEST(InvalidOptions, NegativeRetryCount_ThrowsInvalidArg) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--retry-count", "-1"}, "retry-count must be >= 0");
    RemoveTempWorkspace(ws);
}

TEST(InvalidOptions, RemovedMaxDepthOption_ThrowsUnknownOption) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--max-depth", "5"}, "Unknown option");
    RemoveTempWorkspace(ws);
}

TEST(InvalidOptions, RemovedCacheDirOption_ThrowsUnknownOption) {
    std::string ws = CreateTempWorkspace();
    ExpectThrowsInvalidArg({"-w", ws, "--cache-dir", "/tmp/cache"}, "Unknown option");
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: HelpRequested
// ===========================================================================

TEST(HelpRequested, LongHelpFlag_ThrowsHelpRequested) {
    ExpectThrowsHelp({"--help"});
}

TEST(HelpRequested, ShortHelpFlag_ThrowsHelpRequested) {
    ExpectThrowsHelp({"-h"});
}

TEST(HelpRequested, HelpExceptionMessage) {
    HelpRequested ex;
    EXPECT_STREQ(ex.what(), "Help requested");
}

// ===========================================================================
// Test Suite: ParseOutputFormat (direct static method)
// ===========================================================================

TEST(ParseOutputFormat, ConsoleStr_ReturnsConsole) {
    EXPECT_EQ(CommandLineArgs::ParseOutputFormat("console"), OutputFormat::CONSOLE);
}

TEST(ParseOutputFormat, TextStr_ReturnsConsole) {
    EXPECT_EQ(CommandLineArgs::ParseOutputFormat("text"), OutputFormat::CONSOLE);
}

TEST(ParseOutputFormat, MarkdownStr_ReturnsMarkdown) {
    EXPECT_EQ(CommandLineArgs::ParseOutputFormat("markdown"), OutputFormat::MARKDOWN);
}

TEST(ParseOutputFormat, MdStr_ReturnsMarkdown) {
    EXPECT_EQ(CommandLineArgs::ParseOutputFormat("md"), OutputFormat::MARKDOWN);
}

TEST(ParseOutputFormat, JsonStr_ReturnsJson) {
    EXPECT_EQ(CommandLineArgs::ParseOutputFormat("json"), OutputFormat::JSON);
}

TEST(ParseOutputFormat, HtmlStr_ReturnsHtml) {
    EXPECT_EQ(CommandLineArgs::ParseOutputFormat("html"), OutputFormat::HTML);
}

TEST(ParseOutputFormat, InvalidStr_ThrowsInvalidArg) {
    EXPECT_THROW(CommandLineArgs::ParseOutputFormat("xml"), std::invalid_argument);
}

TEST(ParseOutputFormat, EmptyStr_ThrowsInvalidArg) {
    EXPECT_THROW(CommandLineArgs::ParseOutputFormat(""), std::invalid_argument);
}

TEST(ParseOutputFormat, UppercaseStr_ThrowsInvalidArg) {
    EXPECT_THROW(CommandLineArgs::ParseOutputFormat("JSON"), std::invalid_argument);
}

// ===========================================================================
// Test Suite: SetPort
// ===========================================================================

TEST(SetPort, ValidPort_SetsPort) {
    CommandLineArgs args;
    args.SetPort("8080");
    EXPECT_EQ(args.port, 8080);
}

TEST(SetPort, Port1_IsValid) {
    CommandLineArgs args;
    args.SetPort("1");
    EXPECT_EQ(args.port, 1);
}

TEST(SetPort, Port65535_IsValid) {
    CommandLineArgs args;
    args.SetPort("65535");
    EXPECT_EQ(args.port, 65535);
}

TEST(SetPort, Port0_ThrowsInvalidArg) {
    CommandLineArgs args;
    EXPECT_THROW(args.SetPort("0"), std::invalid_argument);
}

TEST(SetPort, NegativePort_ThrowsInvalidArg) {
    CommandLineArgs args;
    EXPECT_THROW(args.SetPort("-1"), std::invalid_argument);
}

TEST(SetPort, PortTooLarge_ThrowsInvalidArg) {
    CommandLineArgs args;
    EXPECT_THROW(args.SetPort("65536"), std::invalid_argument);
}

TEST(SetPort, NonNumeric_ThrowsInvalidArg) {
    CommandLineArgs args;
    EXPECT_THROW(args.SetPort("abc"), std::invalid_argument);
}

TEST(SetPort, EmptyString_ThrowsInvalidArg) {
    CommandLineArgs args;
    EXPECT_THROW(args.SetPort(""), std::invalid_argument);
}

// ===========================================================================
// Test Suite: Validate
// ===========================================================================

TEST(Validate, EmptyWorkspace_ThrowsInvalidArg) {
    CommandLineArgs args;
    args.workspace_path = "";
    args.ui_mode = false;
    EXPECT_THROW(args.Validate(), std::invalid_argument);
}

TEST(Validate, EmptyWorkspace_UiMode_Succeeds) {
    CommandLineArgs args;
    args.workspace_path = "";
    args.ui_mode = true;
    EXPECT_NO_THROW(args.Validate());
}

TEST(Validate, NonExistentPath_ThrowsInvalidArg) {
    CommandLineArgs args;
    args.workspace_path = "/nonexistent/path/that/does/not/exist";
    EXPECT_THROW(args.Validate(), std::invalid_argument);
}

TEST(Validate, FileAsWorkspace_ThrowsInvalidArg) {
    // /tmp is a directory, but not a bazel workspace
    // Create a regular file and try to use it as workspace
    std::string tmpfile = "/tmp/bazel_test_file_" + std::to_string(::getpid());
    FILE* f = fopen(tmpfile.c_str(), "w");
    ASSERT_NE(f, nullptr);
    fclose(f);

    CommandLineArgs args;
    args.workspace_path = tmpfile;
    EXPECT_THROW(args.Validate(), std::invalid_argument);

    remove(tmpfile.c_str());
}

TEST(Validate, DirectoryWithoutWorkspaceFile_ThrowsInvalidArg) {
    // /tmp exists but is not a Bazel workspace
    CommandLineArgs args;
    args.workspace_path = "/tmp";
    EXPECT_THROW(args.Validate(), std::invalid_argument);
}

TEST(Validate, ValidBazelWorkspace_Succeeds) {
    std::string ws = CreateTempWorkspace();
    CommandLineArgs args;
    args.workspace_path = ws;
    args.bazel_binary = "/usr/bin/true";
    EXPECT_NO_THROW(args.Validate());
    RemoveTempWorkspace(ws);
}

TEST(Validate, BuildTimeRejectsCsvFormat) {
    std::string ws = CreateTempWorkspace();
    CommandLineArgs args;
    args.workspace_path = ws;
    args.bazel_binary = "/usr/bin/true";
    args.execute_function = ExecuteFunction::BUILD_TIME_ANALYZE;
    args.output_format = OutputFormat::CSV;
    ExpectValidateThrowsWithMessage(
        args, "Output format is not supported for build-time analysis");
    RemoveTempWorkspace(ws);
}

TEST(Validate, BuildTimeRejectsDotAndSarifFormats) {
    std::string ws = CreateTempWorkspace();
    CommandLineArgs args;
    args.workspace_path = ws;
    args.bazel_binary = "/usr/bin/true";
    args.execute_function = ExecuteFunction::BUILD_TIME_ANALYZE;

    args.output_format = OutputFormat::DOT;
    ExpectValidateThrowsWithMessage(
        args, "Output format is not supported for build-time analysis");
    args.output_format = OutputFormat::SARIF;
    ExpectValidateThrowsWithMessage(
        args, "Output format is not supported for build-time analysis");
    RemoveTempWorkspace(ws);
}

TEST(Validate, CycleRejectsCsvFormat) {
    std::string ws = CreateTempWorkspace();
    CommandLineArgs args;
    args.workspace_path = ws;
    args.bazel_binary = "/usr/bin/true";
    args.execute_function = ExecuteFunction::CYCLIC_DEPENDENCY_DETECTION;
    args.output_format = OutputFormat::CSV;
    ExpectValidateThrowsWithMessage(
        args, "Output format 'csv' is not supported for cycle analysis");
    RemoveTempWorkspace(ws);
}

TEST(Validate, RejectsShellMetacharactersInTargetScope) {
    std::string ws = CreateTempWorkspace();
    CommandLineArgs args;
    args.workspace_path = ws;
    args.bazel_binary = "/usr/bin/true";
    args.target_scope = "//foo/...'; rm -rf /";
    EXPECT_THROW(args.Validate(), std::invalid_argument);
    RemoveTempWorkspace(ws);
}

// ===========================================================================
// Test Suite: PrintHelp
// ===========================================================================

TEST(PrintHelp, OutputsUsageHeader) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("Bazel Dependency Analyzer"), std::string::npos);
}

TEST(PrintHelp, OutputsUsageLine) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("Usage:"), std::string::npos);
}

TEST(PrintHelp, OutputsWorkspaceOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--workspace"), std::string::npos);
}

TEST(PrintHelp, OutputsVerboseOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--verbose"), std::string::npos);
}

TEST(PrintHelp, OutputsQuietOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--quiet"), std::string::npos);
}

TEST(PrintHelp, OutputsUnusedOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--unused"), std::string::npos);
}

TEST(PrintHelp, OutputsFormatOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--format"), std::string::npos);
    EXPECT_NE(output.find("console"), std::string::npos);
    EXPECT_NE(output.find("json"), std::string::npos);
    EXPECT_NE(output.find("markdown"), std::string::npos);
    EXPECT_NE(output.find("html"), std::string::npos);
}

TEST(PrintHelp, OutputsTargetOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--target"), std::string::npos);
}

TEST(PrintHelp, OutputsExcludeOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--exclude"), std::string::npos);
}

TEST(PrintHelp, DoesNotAdvertiseUnsupportedMaxDepthOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_EQ(output.find("--max-depth"), std::string::npos);
}

TEST(PrintHelp, DoesNotAdvertiseUnsupportedCacheDirOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_EQ(output.find("--cache-dir"), std::string::npos);
}

TEST(PrintCompletion, DoesNotAdvertiseRemovedOptions) {
    for (const char* shell : {"bash", "zsh", "fish"}) {
        std::ostringstream oss;
        CommandLineArgs::PrintCompletion(oss, shell);
        const std::string output = oss.str();
        EXPECT_EQ(output.find("--max-depth"), std::string::npos) << shell;
        EXPECT_EQ(output.find("--cache-dir"), std::string::npos) << shell;
    }
}

TEST(PrintHelp, OutputsTestsOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--tests"), std::string::npos);
}

TEST(PrintHelp, OutputsTimeOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--time"), std::string::npos);
}

TEST(PrintHelp, OutputsUiOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--ui"), std::string::npos);
}

TEST(PrintHelp, OutputsPortOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--port"), std::string::npos);
}

TEST(PrintHelp, OutputsHelpOption) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("--help"), std::string::npos);
}

TEST(PrintHelp, OutputsExamples) {
    std::ostringstream oss;
    CommandLineArgs::PrintHelp(oss);
    std::string output = oss.str();
    EXPECT_NE(output.find("Examples:"), std::string::npos);
}

// ===========================================================================
// Test Suite: CombinedFlags
// ===========================================================================

TEST(CombinedFlags, MultipleFlagsTogether) {
    std::string ws = CreateTempWorkspace();
    auto args = ParseArgs({
        "-w", ws,
        "-v",
        "-u",
        "-f", "json",
        "--target", "//foo:bar",
        "--exclude", "//third_party/...",
        "-t",
        "-o", "report.json",
    });

    EXPECT_EQ(args.workspace_path, ws);
    EXPECT_TRUE(args.verbose);
    EXPECT_EQ(args.execute_function, ExecuteFunction::UNUSED_DEPENDENCY_CHECK);
    EXPECT_EQ(args.output_format, OutputFormat::JSON);
    EXPECT_EQ(args.target_scope, "//foo:bar");
    ASSERT_EQ(args.exclude_patterns.size(), 1u);
    EXPECT_EQ(args.exclude_patterns[0], "//third_party/...");
    EXPECT_TRUE(args.include_tests);
    EXPECT_EQ(args.output_path, "report.json");

    RemoveTempWorkspace(ws);
}

TEST(CombinedFlags, UiWithPortAndVerbose) {
    auto args = ParseArgs({
        "--ui",
        "--port", "3000",
        "-v",
    });

    EXPECT_TRUE(args.ui_mode);
    EXPECT_EQ(args.port, 3000);
    EXPECT_TRUE(args.verbose);
}

TEST(CombinedFlags, NoArgs_ThrowsEmptyWorkspace) {
    // No arguments: workspace_path is empty, not ui_mode -> Validate throws
    ExpectThrowsInvalidArg({}, "Workspace path is required");
}

// ===========================================================================
// Test Suite: RequireValue
// ===========================================================================

TEST(RequireValue, ReturnsNextArg) {
    std::vector<std::string> all = {"prog", "--workspace", "/tmp"};
    auto argv = MakeArgv(all);
    int index = 1;
    std::string val = CommandLineArgs::RequireValue(
        static_cast<int>(argv.size()), argv.data(), index, "--workspace");
    EXPECT_EQ(val, "/tmp");
    // index should be advanced past the value
    EXPECT_EQ(index, 2);
    FreeArgv(argv);
}

TEST(RequireValue, MissingValue_ThrowsInvalidArg) {
    std::vector<std::string> all = {"prog", "--workspace"};
    auto argv = MakeArgv(all);
    int index = 1;
    EXPECT_THROW(
        CommandLineArgs::RequireValue(
            static_cast<int>(argv.size()), argv.data(), index, "--workspace"),
        std::invalid_argument);
    FreeArgv(argv);
}
