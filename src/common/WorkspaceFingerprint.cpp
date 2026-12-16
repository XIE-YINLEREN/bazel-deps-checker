#include "WorkspaceFingerprint.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

struct FingerprintEntry {
    std::string relative_path;
    std::uint64_t size;
    std::uint64_t mtime;
};

bool IsSkippedDirectoryName(const std::string& name) {
    return name == ".git" || name == "bazel-bin" || name == "bazel-out" ||
           name == "bazel-testlogs" || name == ".cache";
}

bool IsSourceExtension(std::string extension) {
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    static const std::vector<std::string> kSourceExtensions = {
        ".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp", ".hxx", ".h++", ".inc",
        ".inl", ".m", ".mm"};
    return std::find(kSourceExtensions.begin(), kSourceExtensions.end(), extension) !=
           kSourceExtensions.end();
}

bool IsTrackedFile(const fs::path& path, bool include_sources) {
    const std::string filename = path.filename().string();
    if (filename == "WORKSPACE" || filename == "WORKSPACE.bazel" || filename == "MODULE.bazel" ||
        filename == "BUILD" || filename == "BUILD.bazel") {
        return true;
    }

    const std::string extension = path.extension().string();
    if (extension == ".bzl") {
        return true;
    }
    return include_sources && IsSourceExtension(extension);
}

std::string ToHex64(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::nouppercase << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

}  // namespace

bool IsTrackedWorkspaceFile(const std::filesystem::path& path) {
    return IsTrackedFile(path, /*include_sources=*/true);
}

std::string ComputeWorkspaceFingerprint(const std::string& workspace_path, bool include_sources) {
    if (workspace_path.empty()) {
        return "missing";
    }

    const fs::path workspace(workspace_path);
    std::error_code ec;
    if (!fs::exists(workspace, ec) || ec || !fs::is_directory(workspace, ec) || ec) {
        return "missing";
    }

    std::vector<FingerprintEntry> entries;
    for (fs::recursive_directory_iterator it(
             workspace, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end;
         it.increment(ec)) {
        if (ec) {
            break;
        }

        const fs::directory_entry& entry = *it;
        std::error_code status_ec;
        if (entry.is_directory(status_ec)) {
            if (!status_ec && IsSkippedDirectoryName(entry.path().filename().string())) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (status_ec || !entry.is_regular_file(status_ec) || status_ec) {
            continue;
        }
        if (!IsTrackedFile(entry.path(), include_sources)) {
            continue;
        }

        std::error_code stat_ec;
        const auto size = fs::file_size(entry.path(), stat_ec);
        if (stat_ec) {
            continue;
        }
        const auto write_time = fs::last_write_time(entry.path(), stat_ec);
        if (stat_ec) {
            continue;
        }

        // Iterator paths are built from the workspace root, so lexical
        // relativization is sufficient and avoids per-file realpath resolution.
        fs::path relative = entry.path().lexically_relative(workspace);
        if (relative.empty()) {
            std::error_code rel_ec;
            relative = fs::relative(entry.path(), workspace, rel_ec);
            if (rel_ec || relative.empty()) {
                continue;
            }
        }

        entries.push_back(FingerprintEntry{
            relative.generic_string(),
            static_cast<std::uint64_t>(size),
            static_cast<std::uint64_t>(write_time.time_since_epoch().count())});
    }

    std::sort(entries.begin(), entries.end(), [](const FingerprintEntry& left,
                                                 const FingerprintEntry& right) {
        return left.relative_path < right.relative_path;
    });

    std::uint64_t hash = kFnvOffsetBasis;
    auto mix_byte = [&hash](unsigned char byte) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= kFnvPrime;
    };
    auto mix_u64 = [&mix_byte](std::uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            mix_byte(static_cast<unsigned char>((value >> shift) & 0xFFU));
        }
    };

    for (const FingerprintEntry& entry : entries) {
        for (unsigned char byte : entry.relative_path) {
            mix_byte(byte);
        }
        mix_u64(entry.size);
        mix_u64(entry.mtime);
    }

    return ToHex64(hash);
}
