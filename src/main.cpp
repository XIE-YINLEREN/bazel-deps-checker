#include "cli/CommandLine.h"
#include "log/logger.h"
#include "runtime/BazelAnalyzerSDK.h"
#include "runtime/WebServer.h"

#include <cctype>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

LogLevel ParseLogLevel(const std::string& value) {
    std::string upper;
    upper.reserve(value.size());
    for (unsigned char ch : value) {
        upper.push_back(static_cast<char>(std::toupper(ch)));
    }
    if (upper == "TRACE") return LogLevel::TRACE;
    if (upper == "DEBUG") return LogLevel::DEBUG;
    if (upper == "INFO") return LogLevel::INFO;
    if (upper == "WARN") return LogLevel::WARN;
    if (upper == "ERROR") return LogLevel::ERROR;
    if (upper == "FATAL") return LogLevel::FATAL;
    if (upper == "OFF") return LogLevel::OFF;
    throw std::invalid_argument("Invalid log level: " + value);
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        CommandLineArgs args = CommandLineArgs::Parse(argc, argv);

        LogLevel log_level = ParseLogLevel(args.log_level);
        if (args.verbose && static_cast<int>(log_level) > static_cast<int>(LogLevel::DEBUG)) {
            log_level = LogLevel::DEBUG;
        }
        if (args.quiet) {
            log_level = LogLevel::ERROR;
        }
        Logger::getInstance().setLogLevel(log_level);
        Logger::getInstance().setConsoleLogLevel(log_level);

        if (args.ui_mode) {
            WebServer server(std::move(args));
            return server.Run();
        }

        BazelAnalyzerSDK sdk(std::move(args));
        sdk.executeCommand();
        return 0;
    } catch (const HelpRequested&) {
        CommandLineArgs::PrintHelp(std::cout);
        return 0;
    } catch (const VersionRequested&) {
        CommandLineArgs::PrintVersion(std::cout);
        return 0;
    } catch (const CompletionRequested& e) {
        CommandLineArgs::PrintCompletion(std::cout, e.shell());
        return 0;
    } catch (const DryRunRequested&) {
        // Dry run info already printed by Parse()
        return 0;
    } catch (const std::invalid_argument& e) {
        std::cerr << "Error: " << e.what() << "\n\n";
        CommandLineArgs::PrintHelp(std::cerr);
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        return 1;
    }
}
