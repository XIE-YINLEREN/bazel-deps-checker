#pragma once

#include <filesystem>
#include <string>

std::string ComputeWorkspaceFingerprint(const std::string& workspace_path, bool include_sources);

// Returns true when the path matches the unified workspace file set used for
// fingerprinting and watch-state tracking (WORKSPACE/BUILD/MODULE files, .bzl
// files, and source extensions).
bool IsTrackedWorkspaceFile(const std::filesystem::path& path);
