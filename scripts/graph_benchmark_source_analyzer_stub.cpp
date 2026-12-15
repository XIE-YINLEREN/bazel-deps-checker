#include "analysis/SourceAnalyzer.h"

SourceAnalyzer::SourceAnalyzer(
    const std::unordered_map<std::string, BazelTarget>& targets,
    const std::string workspace_path)
    : workspace_path_(std::move(workspace_path)), targets_(targets) {}

SourceAnalyzer::~SourceAnalyzer() = default;

bool SourceAnalyzer::IsDependencyNeeded(
    const std::string& target_name,
    const std::string& dependency) {
    (void)target_name;
    (void)dependency;
    return false;
}
