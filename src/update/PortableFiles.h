#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace iris::portable {

namespace fs = std::filesystem;
using Manifest = std::map<fs::path, std::string>;
inline constexpr wchar_t kManifest[] = L"iris-payload.sha256";
inline constexpr wchar_t kApplyExe[] = L"IrisApply.exe";

bool plainEntry(const fs::path& path, bool directory);
bool allowedPayload(const fs::path& relative);
bool readManifest(const fs::path& root, Manifest& entries);
std::string sha256(const fs::path& file);
std::wstring fileVersion(const fs::path& file);
bool validStageName(const std::wstring& name);
bool otherInstanceRunning(const fs::path& installation);

// Both passes use the same checks. The second runs after the host has exited.
struct Plan {
    Manifest before;
    Manifest after;
    std::string oldDigest;
    std::string newDigest;
    std::wstring version;
};
bool prepare(const fs::path& stage, Plan& plan, std::wstring& error);
bool install(const fs::path& stage, const Plan& plan, std::wstring& error);
bool rollback(const fs::path& stage, const Plan& plan);
void discard(const fs::path& stage, const Plan& plan);

} // namespace iris::portable
