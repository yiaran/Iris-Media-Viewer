#include "update/PortableFiles.h"
#include <windows.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <set>
#include <vector>

namespace iris::portable {

bool plainEntry(const fs::path& path, bool directory) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
           !!(attr & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

std::string sha256(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) < 0) return {};
    unsigned char data[65536];
    bool ok = true;
    while (input) {
        input.read(reinterpret_cast<char*>(data), sizeof(data));
        if (input.gcount() && BCryptHashData(hash, data, static_cast<ULONG>(input.gcount()), 0) < 0) {
            ok = false;
            break;
        }
    }
    unsigned char digest[32];
    ok = ok && input.eof() && !input.bad() && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
    BCryptDestroyHash(hash);
    if (!ok) return {};
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (auto byte : digest) {
        out += hex[byte >> 4];
        out += hex[byte & 15];
    }
    return out;
}

namespace {
std::wstring folded(std::wstring text) {
    for (auto& c : text) c = wchar_t(std::towlower(c));
    return text;
}

bool missing(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const auto reason = GetLastError();
    return reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND;
}

bool checked(const fs::path& root, const fs::path& relative, const std::string& expected) {
    const auto file = root / relative;
    return plainEntry(file.parent_path(), true) && plainEntry(file, false)
        && !expected.empty() && sha256(file) == expected;
}

bool requiredFiles(const Manifest& files) {
    for (const auto* name : {L"Iris.exe", L"IrisHost.exe", L"Uninstall.exe", L"Qt6Core.dll",
                             L"Qt6Gui.dll", L"Qt6Widgets.dll", L"Qt6Multimedia.dll",
                             L"platforms\\qwindows.dll", L"imageformats\\qjpeg.dll",
                             L"multimedia\\ffmpegmediaplugin.dll"}) {
        if (!files.contains(name)) return false;
    }
    return true;
}

bool ensureParent(const fs::path& path) {
    const auto parent = path.parent_path();
    return plainEntry(parent, true) || (missing(parent) && CreateDirectoryW(parent.c_str(), nullptr));
}

bool replaceFile(const fs::path& from, const fs::path& to, bool replace) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH |
                       (replace ? MOVEFILE_REPLACE_EXISTING : 0)) != FALSE;
}
} // namespace

bool otherInstanceRunning(const fs::path& installation) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &entry); ok; ok = Process32NextW(snap, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId() ||
            (_wcsicmp(entry.szExeFile, L"IrisHost.exe") && _wcsicmp(entry.szExeFile, L"Iris.exe") &&
             _wcsicmp(entry.szExeFile, L"Uninstall.exe"))) continue;
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!proc) continue;
        wchar_t image[32768]{};
        DWORD length = DWORD(std::size(image));
        if (QueryFullProcessImageNameW(proc, 0, image, &length)) {
            std::error_code ec;
            found = fs::equivalent(fs::path(image).parent_path(), installation, ec);
        }
        CloseHandle(proc);
        if (found) break;
    }
    CloseHandle(snap);
    return found;
}

bool validStageName(const std::wstring& name) {
    constexpr std::wstring_view prefix = L".iris-update-";
    return name.size() == prefix.size() + 32 && name.starts_with(prefix) &&
        name.find_first_not_of(L"0123456789abcdef", prefix.size()) == std::wstring::npos;
}

bool allowedPayload(const fs::path& relative) {
    if (relative.empty() || relative.has_root_path()) return false;
    const auto name = relative.filename().wstring();
    if (!relative.has_parent_path() && (name == L"Iris.exe" || name == L"IrisHost.exe" || name == L"Uninstall.exe"))
        return true;
    if (name.size() < 5 || name.front() == L'.' || !name.ends_with(L".dll") ||
        name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.-") != std::wstring::npos)
        return false;
    const auto stem = folded(name.substr(0, name.find(L'.')));
    if (stem == L"nul" || stem == L"aux" || stem == L"prn" || stem == L"con" ||
        (stem.size() == 4 && (stem.starts_with(L"com") || stem.starts_with(L"lpt")) && std::iswdigit(stem.back()))) return false;
    const auto parent = relative.parent_path().wstring();
    static constexpr const wchar_t* folders[]{L"", L"generic", L"iconengines", L"imageformats", L"multimedia",
                                               L"networkinformation", L"platforms", L"styles", L"tls"};
    return std::find(std::begin(folders), std::end(folders), parent) != std::end(folders);
}

bool readManifest(const fs::path& root, Manifest& entries) {
    entries.clear();
    if (!plainEntry(root, true) || !plainEntry(root / kManifest, false)) return false;
    std::error_code ec;
    if (fs::file_size(root / kManifest, ec) > 128 * 1024 || ec) return false;
    std::ifstream input(root / kManifest, std::ios::binary);
    std::set<std::wstring> seen;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (entries.size() >= 256 || line.size() < 67 || line.size() > 240 || line.substr(64, 2) != "  " ||
            line.substr(0, 64).find_first_not_of("0123456789ABCDEF") != std::string::npos ||
            line.substr(66).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.-\\") != std::string::npos ||
            line.find("\\\\", 66) != std::string::npos) return false;
        const fs::path relative(line.substr(66));
        if (!allowedPayload(relative) || !seen.insert(folded(relative.wstring())).second) return false;
        entries.emplace(relative, line.substr(0, 64));
    }
    return input.eof() && !input.bad() && entries.contains(L"Iris.exe") && entries.contains(L"IrisHost.exe")
        && entries.contains(L"Uninstall.exe");
}

std::wstring fileVersion(const fs::path& file) {
    DWORD ignored{};
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!size || size > 1024 * 1024) return {};
    std::vector<unsigned char> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length{};
    if (!GetFileVersionInfoW(file.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) ||
        length < sizeof(VS_FIXEDFILEINFO) || info->dwSignature != 0xfeef04bd || LOWORD(info->dwFileVersionLS)) return {};
    return std::to_wstring(HIWORD(info->dwFileVersionMS)) + L"." +
        std::to_wstring(LOWORD(info->dwFileVersionMS)) + L"." + std::to_wstring(HIWORD(info->dwFileVersionLS));
}

bool prepare(const fs::path& stage, Plan& plan, std::wstring& error) {
    const auto root = stage.parent_path();
    const auto next = stage / L"next";
    plan = {};
    error = L"更新目录或文件清单无效，请使用官方便携包。";
    if (!validStageName(stage.filename().wstring()) || !root.is_absolute() || root == root.root_path() ||
        !plainEntry(stage, true) || !missing(stage / L"backup") ||
        !readManifest(root, plan.before) || !readManifest(next, plan.after) ||
        !requiredFiles(plan.before) || !requiredFiles(plan.after)) return false;

    plan.oldDigest = sha256(root / kManifest);
    plan.newDigest = sha256(next / kManifest);
    if (plan.oldDigest.empty() || plan.newDigest.empty() || plan.oldDigest == plan.newDigest) return false;
    for (const auto& [rel, hash] : plan.before) {
        if (!checked(root, rel, hash)) {
            error = L"当前版本的文件已修改、缺失或不可读取，已停止覆盖。\n" + rel.wstring();
            return false;
        }
    }
    for (const auto& [rel, hash] : plan.after) {
        const auto file = root / rel;
        const auto old = plan.before.find(rel);
        if (old == plan.before.end() && (!missing(file) ||
                (!plainEntry(file.parent_path(), true) && !missing(file.parent_path())))) {
            error = L"新组件与现有文件或链接冲突，已保留原文件。\n" + rel.wstring();
            return false;
        }
        if (old != plan.before.end() && old->second == hash) continue;
        if (!checked(next, rel, hash)) {
            error = L"更新包缺少必要组件，或组件校验失败。\n" + rel.wstring();
            return false;
        }
    }
    for (const auto* name : {L"IrisHost.exe", L"Iris.exe", L"Uninstall.exe"}) {
        const auto version = fileVersion(next / name);
        if (plan.version.empty()) plan.version = version;
        if (version.empty() || version != plan.version) {
            error = L"更新包中的程序版本不一致。";
            return false;
        }
    }
    return true;
}

// Never overwrite a file that appeared or changed after preflight. Back up every
// affected original before the first replacement, and commit the manifest last.
bool install(const fs::path& stage, const Plan& plan, std::wstring& error) {
    const auto root = stage.parent_path();
    const auto next = stage / L"next";
    const auto backup = stage / L"backup";
    error = L"无法创建回滚备份，请检查磁盘空间和目录权限。";
    if (!validStageName(stage.filename().wstring()) || !plainEntry(stage, true) ||
        !CreateDirectoryW(backup.c_str(), nullptr)) return false;
    auto save = [&](const fs::path& rel, const std::string& hash) {
        const auto out = backup / rel;
        return ensureParent(out) && checked(root, rel, hash) &&
               CopyFileW((root / rel).c_str(), out.c_str(), TRUE) && checked(backup, rel, hash);
    };
    if (!save(kManifest, plan.oldDigest)) return false;
    for (const auto& [rel, hash] : plan.before) {
        const auto it = plan.after.find(rel);
        if (it != plan.after.end() && it->second == hash) continue;
        if (!save(rel, hash)) return false;
    }
    auto commit = [&](const fs::path& rel, const std::string& hash, const std::string& previous) {
        const auto file = root / rel;
        if (!ensureParent(file) || !checked(next, rel, hash) ||
            (previous.empty() ? !missing(file) : !checked(root, rel, previous))) return false;
        return replaceFile(next / rel, file, !previous.empty());
    };
    for (const auto& [rel, hash] : plan.after) {
        const auto old = plan.before.find(rel);
        if (old != plan.before.end() && old->second == hash) continue;
        error = L"无法替换组件，请关闭占用程序后重试。\n" + rel.wstring();
        if (!commit(rel, hash, old == plan.before.end() ? std::string{} : old->second)) return false;
    }
    for (const auto& [rel, hash] : plan.before) {
        if (plan.after.contains(rel)) continue;
        error = L"无法清理旧版组件。\n" + rel.wstring();
        if (!checked(root, rel, hash) || !DeleteFileW((root / rel).c_str())) return false;
    }
    error = L"更新清单写入失败。";
    if (!commit(kManifest, plan.newDigest, plan.oldDigest)) return false;
    error.clear();
    return true;
}

bool rollback(const fs::path& stage, const Plan& plan) {
    const auto root = stage.parent_path();
    const auto backup = stage / L"backup";
    if (!validStageName(stage.filename().wstring()) || !plainEntry(stage, true)) return false;
    bool ok = true;
    for (const auto& [rel, hash] : plan.after) {
        if (plan.before.contains(rel) || missing(root / rel)) continue;
        // A file that is still in next/ was never moved by this transaction.
        if (!missing(stage / L"next" / rel)) continue;
        if (!checked(root, rel, hash) || !DeleteFileW((root / rel).c_str())) ok = false;
        if (rel.has_parent_path()) RemoveDirectoryW((root / rel.parent_path()).c_str());
    }
    const auto restore = [&](const fs::path& rel, const std::string& hash, const std::string& replacement) {
        if (checked(root, rel, hash)) return true;
        if (!plainEntry(backup, true) || !checked(backup, rel, hash)) return false;
        const auto target = root / rel;
        const bool exists = !missing(target);
        if (exists && !checked(root, rel, replacement)) return false;
        return ensureParent(target) && replaceFile(backup / rel, target, exists) && checked(root, rel, hash);
    };
    for (const auto& [rel, hash] : plan.before) {
        auto newer = plan.after.find(rel);
        if (newer != plan.after.end() && newer->second == hash) continue;
        if (!restore(rel, hash, newer == plan.after.end() ? std::string{} : newer->second)) ok = false;
    }
    return restore(kManifest, plan.oldDigest, plan.newDigest) && ok;
}

void discard(const fs::path& stage, const Plan& plan) {
    if (!validStageName(stage.filename().wstring()) || !plainEntry(stage, true)) return;
    const auto clean = [](const fs::path& dir, const Manifest& entries, const std::string& digest) {
        if (!plainEntry(dir, true)) return;
        for (const auto& [rel, hash] : entries) {
            if (checked(dir, rel, hash)) DeleteFileW((dir / rel).c_str());
            if (rel.has_parent_path()) RemoveDirectoryW((dir / rel.parent_path()).c_str());
        }
        if (checked(dir, kManifest, digest)) DeleteFileW((dir / kManifest).c_str());
        RemoveDirectoryW(dir.c_str());
    };
    clean(stage / L"next", plan.after, plan.newDigest);
    clean(stage / L"backup", plan.before, plan.oldDigest);
}

} // namespace iris::portable
