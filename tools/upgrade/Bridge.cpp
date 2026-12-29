#include "Bridge.h"
#include "update/ApplyUpdate.h"
#include "update/PortableFiles.h"

#include <bcrypt.h>
#include <array>

namespace iris::portable {
namespace {
constexpr auto original = "75C350DAE378C43A26D531B53341E8630A700247A0A8DB6B2E783AF14F30155A";
constexpr std::array files{L"Iris.exe", L"IrisHost.exe", L"Uninstall.exe", kManifest};

bool extract(HMODULE module, WORD id, const fs::path& file) {
    HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) return false;
    const DWORD bytes = SizeofResource(module, resource);
    HGLOBAL block = LoadResource(module, resource);
    const auto* data = block ? LockResource(block) : nullptr;
    if (!data || !bytes || bytes > 16 * 1024 * 1024) return false;
    HANDLE out = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    const bool ok = WriteFile(out, data, bytes, &count, nullptr) && count == bytes && FlushFileBuffers(out);
    CloseHandle(out);
    return ok;
}
} // namespace

int upgradeLegacy(HMODULE payload, const fs::path& root, std::wstring& error) {
    error = L"请选择官方 v1.1.0 便携版中包含 Iris.exe 的目录。未改动原文件。";
    if (!root.is_absolute() || root == root.root_path() || !plainEntry(root, true) ||
        !plainEntry(root / kManifest, false) || sha256(root / kManifest) != original) return 1;
    if (otherInstanceRunning(root)) {
        error = L"请先保存编辑，并在托盘菜单中彻底退出该目录中的 Iris，再重新升级。";
        return 1;
    }

    error = L"无法准备更新文件，请检查目录写入权限或可用空间。";
    unsigned char random[16];
    if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return 1;
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring name = L".iris-update-";
    for (auto b : random) {
        name += hex[b >> 4];
        name += hex[b & 15];
    }
    const auto stage = root / name;
    const auto next = stage / L"next";
    if (!CreateDirectoryW(stage.c_str(), nullptr)) return 1;
    int result = 1;
    if (CreateDirectoryW(next.c_str(), nullptr)) {
        bool complete = true;
        for (size_t i = 0; i < files.size(); ++i) {
            if (!extract(payload, WORD(101 + i), next / files[i])) {
                complete = false;
                break;
            }
        }
        Plan plan;
        if (complete && prepare(stage, plan, error) && plan.oldDigest == original && plan.version == L"1.2.0") {
            error.clear();
            result = activate(stage, plan);
        }
        // Never touch backup/. If rollback failed it is the recovery copy.
        if (plainEntry(stage, true) && plainEntry(next, true)) {
            for (auto file : files) DeleteFileW((next / file).c_str());
            RemoveDirectoryW(next.c_str());
        }
    }
    RemoveDirectoryW(stage.c_str());
    return result;
}
} // namespace iris::portable
