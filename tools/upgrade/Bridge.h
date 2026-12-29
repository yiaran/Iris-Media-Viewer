#pragma once
#include <filesystem>
#include <string>
#include <windows.h>

namespace iris::portable {
// Only linked into the one-time v1.1.0 bridge and the release probe.
int upgradeLegacy(HMODULE payload, const std::filesystem::path& root, std::wstring& error);
}
