#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "core/IrisRegistrySpec.h"

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <bcrypt.h>
#include <fstream>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace fs = std::filesystem;

namespace {

constexpr int kIdChkRegistry = 1001;
constexpr int kIdChkUserData = 1002;
constexpr int kIdChkProgramFiles = 1003;
constexpr int kIdBtnUninstall = 1004;
constexpr int kIdBtnCancel = 1005;
constexpr int kIdStatusLabel = 1006;
constexpr int kIdProgressBar = 1007;

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;

struct AppState {
    HWND hwnd = nullptr;
    HWND chkRegistry = nullptr;
    HWND chkUserData = nullptr;
    HWND chkProgramFiles = nullptr;
    HWND btnUninstall = nullptr;
    HWND btnCancel = nullptr;
    HWND statusLabel = nullptr;
    HWND progressBar = nullptr;

    HFONT fontTitle = nullptr;
    HFONT fontBody = nullptr;
    HFONT fontSmall = nullptr;

    fs::path appDir;
    fs::path selfExe;
    fs::path settingsRoot;
    bool portable = false;
    bool busy = false;
};

AppState g_state;

std::wstring toLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return s;
}

int scaleDpi(int px, UINT dpi) {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

fs::path getKnownFolderPath(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw) {
        fs::path p(raw);
        CoTaskMemFree(raw);
        return p.lexically_normal();
    }
    return {};
}

bool samePathInsensitive(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    fs::path na = fs::weakly_canonical(a, ec);
    if (ec) na = a.lexically_normal();
    ec.clear();
    fs::path nb = fs::weakly_canonical(b, ec);
    if (ec) nb = b.lexically_normal();
    return toLower(na.wstring()) == toLower(nb.wstring());
}

// Guard against accidentally deleting Desktop, Downloads, UserProfile, Windows, Program Files, or drive root!
bool isProtectedSystemOrUserRoot(const fs::path& dir) {
    if (dir.empty()) return true;
    const fs::path norm = dir.lexically_normal();
    if (norm == norm.root_path() || norm.filename().empty()) {
        return true;
    }

    const KNOWNFOLDERID protectedFolders[] = {
        FOLDERID_Desktop,
        FOLDERID_Downloads,
        FOLDERID_Documents,
        FOLDERID_Pictures,
        FOLDERID_Videos,
        FOLDERID_Music,
        FOLDERID_Profile,
        FOLDERID_Windows,
        FOLDERID_System,
        FOLDERID_ProgramFiles,
        FOLDERID_ProgramFilesX86,
        FOLDERID_LocalAppData,
        FOLDERID_RoamingAppData
    };
    for (const auto& fid : protectedFolders) {
        const fs::path pf = getKnownFolderPath(fid);
        if (!pf.empty() && samePathInsensitive(norm, pf)) {
            return true;
        }
    }
    return false;
}

struct EnumCloseData {
    DWORD pid = 0;
};

BOOL CALLBACK closeWindowByPidProc(HWND hwnd, LPARAM lParam) {
    auto* data = reinterpret_cast<EnumCloseData*>(lParam);
    DWORD winPid = 0;
    GetWindowThreadProcessId(hwnd, &winPid);
    if (winPid == data->pid && IsWindowVisible(hwnd) && IsWindowEnabled(hwnd) && !GetWindow(hwnd, GW_OWNER)) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

// The same user can have several independent portable copies. Never close by name alone.
bool closeRunningIrisProcesses(const fs::path& appDir) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool ok = Process32FirstW(snap, &pe) != FALSE;
    while (ok) {
        const auto name = toLower(pe.szExeFile);
        if (name == L"iris.exe" || name == L"irishost.exe") {
            HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!proc) {
                if (GetLastError() != ERROR_INVALID_PARAMETER) ok = false;
            } else {
                wchar_t image[32768]{};
                DWORD n = static_cast<DWORD>(std::size(image));
                if (!QueryFullProcessImageNameW(proc, 0, image, &n)) {
                    ok = WaitForSingleObject(proc, 0) == WAIT_OBJECT_0;
                } else if (samePathInsensitive(image, appDir / pe.szExeFile)) {
                    const auto id = std::to_wstring(pe.th32ProcessID);
                    HANDLE request = OpenEventW(EVENT_MODIFY_STATE, FALSE, (iris::regspec::kExitEvent + id).c_str());
                    HANDLE declined = OpenEventW(SYNCHRONIZE, FALSE, (iris::regspec::kExitDeclined + id).c_str());
                    if (request) {
                        SetEvent(request);
                        CloseHandle(request);
                    } else if (name == L"irishost.exe") {
                        // Older builds have no event. Ask only top-level windows to close.
                        EnumCloseData data{pe.th32ProcessID};
                        EnumWindows(closeWindowByPidProc, reinterpret_cast<LPARAM>(&data));
                    }
                    HANDLE waits[]{proc, declined};
                    ok = WaitForMultipleObjects(declined ? 2 : 1, waits, FALSE, 30000) == WAIT_OBJECT_0;
                    if (declined) CloseHandle(declined);
                }
                CloseHandle(proc);
            }
        }
        if (!Process32NextW(snap, &pe)) break;
    }
    CloseHandle(snap);
    return ok;
}

void deleteRegTreeQuiet(HKEY root, const std::wstring& subKey) {
    RegDeleteTreeW(root, subKey.c_str());
}

void deleteRegValueQuiet(HKEY root, const std::wstring& subKey, const std::wstring& valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS) {
        RegDeleteValueW(hKey, valueName.c_str());
        RegCloseKey(hKey);
    }
}

std::wstring readUserSetting(const wchar_t* key, const wchar_t* name) {
    wchar_t value[32768]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS) return {};
    return value;
}

bool ownsCommand(const wchar_t* key, const wchar_t* name, const fs::path& executable) {
    const auto command = readUserSetting(key, name);
    if (command.empty()) return false;
    int argc = 0;
    auto args = CommandLineToArgvW(command.c_str(), &argc);
    const bool owned = args && argc > 0 && samePathInsensitive(args[0], executable);
    if (args) LocalFree(args);
    return owned;
}

void cleanRegistryAssociations() {
    const auto& dir = g_state.appDir;
    const auto run = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    if (ownsCommand(run, iris::regspec::kAutoStartValueName, dir / L"IrisHost.exe")) {
        deleteRegValueQuiet(HKEY_CURRENT_USER, run, iris::regspec::kAutoStartValueName);
    }
    const auto uninstall = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Iris";
    if (samePathInsensitive(readUserSetting(uninstall, L"InstallLocation"), dir))
        deleteRegTreeQuiet(HKEY_CURRENT_USER, uninstall);

    const auto launcher = dir / L"Iris.exe";
    const auto appKey = L"Software\\Classes\\Applications\\Iris.exe";
    if (ownsCommand((std::wstring(appKey) + L"\\shell\\open\\command").c_str(), nullptr, launcher)) {
        deleteRegTreeQuiet(HKEY_CURRENT_USER, appKey);
        deleteRegTreeQuiet(HKEY_CURRENT_USER, iris::regspec::kCapabilitiesPath);
        deleteRegValueQuiet(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", iris::regspec::kRegisteredAppName);
    }
    for (auto id : {iris::regspec::kProgIdImage, iris::regspec::kProgIdVideo, iris::regspec::kProgIdAudio}) {
        const auto key = std::wstring(L"Software\\Classes\\") + id;
        if (!ownsCommand((key + L"\\shell\\open\\command").c_str(), nullptr, launcher)) continue;
        const auto clean = [id](const auto& extensions) {
            for (auto ext : extensions) {
                const auto path = std::wstring(L"Software\\Classes\\.") + ext + L"\\OpenWithProgids";
                deleteRegValueQuiet(HKEY_CURRENT_USER, path, id);
            }
        };
        clean(iris::regspec::kImageExtensions);
        clean(iris::regspec::kVideoExtensions);
        clean(iris::regspec::kAudioExtensions);
        deleteRegTreeQuiet(HKEY_CURRENT_USER, key);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

bool plainEntry(const fs::path& path, bool directory) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
           !!(attr & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

constexpr wchar_t kManifest[] = L"iris-payload.sha256";
struct PayloadFile {
    fs::path relative;
    std::string digest;
};

bool allowedPayload(const fs::path& relative) {
    if (relative.empty() || relative.is_absolute() || relative.has_root_path()) return false;
    const auto name = toLower(relative.filename().wstring());
    if (!relative.has_parent_path() && (name == L"iris.exe" || name == L"irishost.exe" || name == L"uninstall.exe"))
        return true;
    if (relative.extension() != L".dll" || name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789_+.-") != std::wstring::npos)
        return false;
    const auto parent = relative.parent_path().wstring();
    static const wchar_t* folders[]{L"", L"generic", L"iconengines", L"imageformats", L"multimedia",
                                    L"networkinformation", L"platforms", L"styles", L"tls"};
    return std::find(std::begin(folders), std::end(folders), parent) != std::end(folders);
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

bool readPayload(const fs::path& dir, const fs::path& self, std::vector<PayloadFile>& payload) {
    if (!plainEntry(dir, true) || !plainEntry(dir / kManifest, false) ||
        !plainEntry(self, false) || !samePathInsensitive(dir / L"Uninstall.exe", self)) return false;
    std::error_code ec;
    if (fs::file_size(dir / kManifest, ec) > 128 * 1024 || ec) return false;
    std::ifstream input(dir / kManifest);
    bool launcher = false, host = false, uninstaller = false;
    std::string line;
    while (std::getline(input, line)) {
        if (line.size() < 67 || line.size() > 512 || line.substr(64, 2) != "  " ||
            line.substr(0, 64).find_first_not_of("0123456789ABCDEF") != std::string::npos ||
            line.substr(66).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.-\\") != std::string::npos)
            return false;
        const fs::path relative(line.substr(66));
        if (!allowedPayload(relative)) return false;
        if (relative == L"Uninstall.exe") {
            uninstaller = sha256(self) == line.substr(0, 64);
            continue;
        }
        if (relative == L"Iris.exe") launcher = true;
        if (relative == L"IrisHost.exe") host = true;
        payload.push_back({relative, line.substr(0, 64)});
    }
    return input.eof() && launcher && host && uninstaller;
}

void removeSettings(const fs::path& dir) {
    if (!plainEntry(dir, true)) return;
    for (const auto name : {L"config.ini", L"config.lock", L"playback_history.json", L"playback_history.lock"}) {
        const auto file = dir / name;
        if (plainEntry(file, false)) DeleteFileW(file.c_str());
    }
    RemoveDirectoryW(dir.c_str()); // Succeeds only if empty.
}

bool settingsModeUnchanged() {
    const auto flag = g_state.appDir / L"portable.flag";
    if (g_state.portable) return plainEntry(flag, false);
    return !g_state.settingsRoot.empty() && GetFileAttributesW(flag.c_str()) == INVALID_FILE_ATTRIBUTES &&
           GetLastError() == ERROR_FILE_NOT_FOUND;
}

void cleanUserData() {
    // Only touch the location shown in the confirmation, even if the app took
    // time to close and the portable flag was changed in the meantime.
    if (g_state.portable) {
        removeSettings(g_state.settingsRoot);
        DeleteFileW((g_state.appDir / L"portable.flag").c_str());
    } else if (plainEntry(g_state.settingsRoot, true)) {
        removeSettings(g_state.settingsRoot / L"Iris");
        removeSettings(g_state.settingsRoot);
    }
}

bool cleanProgramFiles(const fs::path& dir, const std::vector<PayloadFile>& payload) {
    bool ok = true;
    for (const auto& file : payload) {
        const auto path = dir / file.relative;
        if (!plainEntry(path.parent_path(), true)) continue;
        if (!plainEntry(path, false)) continue; // Never follow junctions, symlinks or directories.
        if (sha256(path) != file.digest) continue; // Keep replaced or modified files.
        if (!DeleteFileW(path.c_str())) ok = false;
    }
    for (const auto& file : payload) {
        if (!file.relative.has_parent_path()) continue;
        auto subdir = dir / file.relative.parent_path();
        if (plainEntry(subdir, true)) RemoveDirectoryW(subdir.c_str());
    }
    return ok;
}

bool scheduleSelfCleanup(const fs::path& self, const fs::path& dir) {
    // Windows normally locks the running executable. Pass names as environment
    // data to a fixed command (never interpolate a directory into shell code).
    // Recheck both hashes after exit. Directory.Delete(path, false) is empty-only.
    wchar_t systemDir[MAX_PATH]{};
    if (!GetSystemDirectoryW(systemDir, MAX_PATH)) return false;
    const auto powershell = fs::path(systemDir) / L"WindowsPowerShell\\v1.0\\powershell.exe";
    const std::string exeHash = sha256(self);
    const std::string manifestHash = sha256(dir / kManifest);
    if (exeHash.empty() || manifestHash.empty()) return false;
    if (!SetEnvironmentVariableW(L"IRIS_CLEANUP_DIR", dir.c_str()) ||
        !SetEnvironmentVariableW(L"IRIS_CLEANUP_PID", std::to_wstring(GetCurrentProcessId()).c_str()) ||
        !SetEnvironmentVariableW(L"IRIS_CLEANUP_EXE", std::wstring(exeHash.begin(), exeHash.end()).c_str()) ||
        !SetEnvironmentVariableW(L"IRIS_CLEANUP_MANIFEST", std::wstring(manifestHash.begin(), manifestHash.end()).c_str()) ||
        !SetEnvironmentVariableW(L"IRIS_CLEANUP_EMPTY", isProtectedSystemOrUserRoot(dir) ? L"0" : L"1")) return false;
    std::wstring command = LR"PS(powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -Command "
        $ErrorActionPreference='Stop'
        $parent=Get-Process -Id $env:IRIS_CLEANUP_PID -ErrorAction SilentlyContinue
        if ($parent -and !$parent.WaitForExit(120000)) {exit 1}
        $folder=$env:IRIS_CLEANUP_DIR
        $exe=[IO.Path]::Combine($folder,'Uninstall.exe')
        $manifest=[IO.Path]::Combine($folder,'iris-payload.sha256')
        foreach ($path in $folder,$exe,$manifest) {
            if ([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint) {exit 1}
        }
        function Test-IrisComponent([string] $file, [string] $expected) {
            $hasher=[Security.Cryptography.SHA256]::Create()
            $stream=[IO.File]::OpenRead($file)
            try {
                return [BitConverter]::ToString($hasher.ComputeHash($stream)).Replace('-','') -eq $expected
            } finally {
                $stream.Dispose()
                $hasher.Dispose()
            }
        }
        if (!(Test-IrisComponent $exe $env:IRIS_CLEANUP_EXE)) {exit 1}
        if (!(Test-IrisComponent $manifest $env:IRIS_CLEANUP_MANIFEST)) {exit 1}
        [IO.File]::Delete($exe)
        [IO.File]::Delete($manifest)
        if ($env:IRIS_CLEANUP_EMPTY -eq '1' -and ![IO.Directory]::GetFileSystemEntries($folder).Length) {
            [IO.Directory]::Delete($folder,$false)
        }
    ")PS";
    STARTUPINFOW si{sizeof(STARTUPINFOW)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(powershell.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, systemDir, &si, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

void setStatusUi(const wchar_t* text, int progress) {
    if (g_state.statusLabel) {
        SetWindowTextW(g_state.statusLabel, text);
    }
    if (g_state.progressBar) {
        SendMessageW(g_state.progressBar, PBM_SETPOS, static_cast<WPARAM>(progress), 0);
    }
    // Pump pending paint messages so UI updates immediately
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool executeUninstall(bool doRegistry, bool doUserData, bool doProgramFiles, bool silent) {
    const auto fail = [silent](const wchar_t* reason) {
        if (!silent) MessageBoxW(g_state.hwnd, reason, L"Iris 轻影", MB_OK | MB_ICONWARNING);
        return false;
    };
    std::vector<PayloadFile> payload;
    if (doProgramFiles && !readPayload(g_state.appDir, g_state.selfExe, payload))
        return fail(L"未找到与此卸载程序匹配的有效发布清单，已停止清理。");

    if (!silent) setStatusUi(L"正在等待此目录中的 Iris 窗口正常退出...", 15);
    if (!closeRunningIrisProcesses(g_state.appDir))
        return fail(L"窗口取消退出或程序仍在运行，卸载已停止。请先保存修改并正常退出。");
    if (doUserData && !settingsModeUnchanged())
        return fail(L"配置位置已变化或无法确认，已停止清理。请检查 portable.flag 后重试。");

    if (doRegistry) {
        if (!silent) setStatusUi(L"正在清理 Windows 文件关联与「打开方式」注册表...", 40);
        cleanRegistryAssociations();
    }
    if (doUserData) {
        if (!silent) setStatusUi(L"正在清理用户配置与播放进度记忆...", 65);
        cleanUserData();
    }
    if (doProgramFiles) {
        if (!silent) setStatusUi(L"正在核对并移除发布清单中的程序文件...", 88);
        if (!cleanProgramFiles(g_state.appDir, payload))
            return fail(L"部分程序文件仍被占用，已保留卸载程序和发布清单，请关闭占用后重试。");
        if (!scheduleSelfCleanup(g_state.selfExe, g_state.appDir))
            return fail(L"程序文件清理完成。系统保留了运行中的 Uninstall.exe 和发布清单，可在退出后手动移除这两个文件。");
    }
    if (!silent) {
        setStatusUi(L"卸载清理完成！", 100);
        MessageBoxW(g_state.hwnd, L"已完成所选清理。额外文件与已修改的组件会保留在原目录。",
                    L"卸载完成 — Iris 轻影", MB_OK | MB_ICONINFORMATION);
    }
    return true;
}

void onUninstallClicked() {
    if (g_state.busy) return;

    const bool doRegistry = (SendMessageW(g_state.chkRegistry, BM_GETCHECK, 0, 0) == BST_CHECKED);
    const bool doUserData = (SendMessageW(g_state.chkUserData, BM_GETCHECK, 0, 0) == BST_CHECKED);
    const bool doFiles = (SendMessageW(g_state.chkProgramFiles, BM_GETCHECK, 0, 0) == BST_CHECKED);

    if (!doRegistry && !doUserData && !doFiles) {
        MessageBoxW(g_state.hwnd, L"请至少勾选一项需要卸载清理的内容。", L"提示", MB_OK | MB_ICONWARNING);
        return;
    }

    std::wstring confirm = L"确认立即执行以下卸载操作吗？\n";
    if (doRegistry) confirm += L"\n• 清理当前用户 Windows 文件关联与右键「打开方式」项";
    if (doUserData) confirm += L"\n• 删除用户配置与续播记录 (" + g_state.settingsRoot.wstring() + L")";
    if (doFiles) confirm += L"\n• 删除程序目录内的 Iris 文件 (" + g_state.appDir.wstring() + L")";

    if (MessageBoxW(g_state.hwnd, confirm.c_str(), L"确认卸载 Iris 轻影",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        return;
    }

    g_state.busy = true;
    EnableWindow(g_state.chkRegistry, FALSE);
    EnableWindow(g_state.chkUserData, FALSE);
    EnableWindow(g_state.chkProgramFiles, FALSE);
    EnableWindow(g_state.btnUninstall, FALSE);
    EnableWindow(g_state.btnCancel, FALSE);

    executeUninstall(doRegistry, doUserData, doFiles, false);
    DestroyWindow(g_state.hwnd);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_state.hwnd = hwnd;
        // Keep clean native light dialog surface matching standard Windows uninstall wizards
        const BOOL forceLightTitle = FALSE;
        if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &forceLightTitle, sizeof(forceLightTitle)))) {
            DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &forceLightTitle, sizeof(forceLightTitle));
        }

        const UINT dpi = GetDpiForWindow(hwnd);
        auto S = [dpi](int v) { return scaleDpi(v, dpi); };

        g_state.fontTitle = CreateFontW(-S(19), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        g_state.fontBody = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        g_state.fontSmall = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");

        HWND lblTitle = CreateWindowExW(0, L"STATIC", L"Iris 轻影 一键卸载程序",
                                        WS_CHILD | WS_VISIBLE,
                                        S(24), S(18), S(430), S(28), hwnd, nullptr, nullptr, nullptr);
        SendMessageW(lblTitle, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontTitle), TRUE);

        const std::wstring dirText = L"程序位置：" + g_state.appDir.wstring();
        HWND lblDir = CreateWindowExW(0, L"STATIC", dirText.c_str(),
                                      WS_CHILD | WS_VISIBLE | SS_PATHELLIPSIS,
                                      S(24), S(50), S(430), S(20), hwnd, nullptr, nullptr, nullptr);
        SendMessageW(lblDir, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontSmall), TRUE);

        g_state.chkRegistry = CreateWindowExW(
            0, L"BUTTON", L"清理 Windows 文件关联与「打开方式」注册表项（HKCU）",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            S(24), S(86), S(430), S(24), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdChkRegistry)), nullptr, nullptr);
        SendMessageW(g_state.chkRegistry, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontBody), TRUE);
        SendMessageW(g_state.chkRegistry, BM_SETCHECK, BST_CHECKED, 0);

        g_state.chkUserData = CreateWindowExW(
            0, L"BUTTON", g_state.portable ? L"清理便携配置与播放进度（IrisData 和 portable.flag）"
                                          : L"清理用户配置与音视频播放进度记录（%LOCALAPPDATA%\\Iris）",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            S(24), S(118), S(430), S(24), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdChkUserData)), nullptr, nullptr);
        SendMessageW(g_state.chkUserData, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontBody), TRUE);
        SendMessageW(g_state.chkUserData, BM_SETCHECK, BST_CHECKED, 0);

        g_state.chkProgramFiles = CreateWindowExW(
            0, L"BUTTON", L"删除 Iris 程序文件与运行时组件（自动保护无关用户文件）",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            S(24), S(150), S(430), S(24), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdChkProgramFiles)), nullptr, nullptr);
        SendMessageW(g_state.chkProgramFiles, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontBody), TRUE);
        SendMessageW(g_state.chkProgramFiles, BM_SETCHECK, BST_CHECKED, 0);

        g_state.statusLabel = CreateWindowExW(
            0, L"STATIC", L"准备就绪：将先自动关闭运行中的 Iris 窗口后再执行清理。",
            WS_CHILD | WS_VISIBLE,
            S(24), S(190), S(430), S(20), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStatusLabel)), nullptr, nullptr);
        SendMessageW(g_state.statusLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontSmall), TRUE);

        g_state.progressBar = CreateWindowExW(
            0, PROGRESS_CLASSW, nullptr,
            WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
            S(24), S(216), S(430), S(16), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdProgressBar)), nullptr, nullptr);
        SendMessageW(g_state.progressBar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

        g_state.btnUninstall = CreateWindowExW(
            0, L"BUTTON", L"一键卸载",
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
            S(254), S(250), S(104), S(34), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnUninstall)), nullptr, nullptr);
        SendMessageW(g_state.btnUninstall, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontBody), TRUE);

        g_state.btnCancel = CreateWindowExW(
            0, L"BUTTON", L"取消",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            S(368), S(250), S(86), S(34), hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnCancel)), nullptr, nullptr);
        SendMessageW(g_state.btnCancel, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontBody), TRUE);
        return 0;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetBkMode(hdc, TRANSPARENT);
        SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }

    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == kIdBtnUninstall) {
            onUninstallClicked();
            return 0;
        }
        if (id == kIdBtnCancel && !g_state.busy) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    }

    case WM_CLOSE:
        if (g_state.busy) return 0;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (g_state.fontTitle) DeleteObject(g_state.fontTitle);
        if (g_state.fontBody) DeleteObject(g_state.fontBody);
        if (g_state.fontSmall) DeleteObject(g_state.fontSmall);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    wchar_t exeBuf[32768] = {};
    const DWORD length = GetModuleFileNameW(nullptr, exeBuf, static_cast<DWORD>(std::size(exeBuf)));
    if (!length || length >= std::size(exeBuf)) return 1;
    g_state.selfExe = fs::path(exeBuf).lexically_normal();
    g_state.appDir = g_state.selfExe.parent_path();

    g_state.portable = GetFileAttributesW((g_state.appDir / L"portable.flag").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (g_state.portable) {
        g_state.settingsRoot = g_state.appDir / L"IrisData";
    } else {
        const fs::path localAppData = getKnownFolderPath(FOLDERID_LocalAppData);
        if (!localAppData.empty()) g_state.settingsRoot = localAppData / L"Iris";
    }

    // Optional unattended CLI mode:
    //   Uninstall.exe --silent [--keep-config] [--keep-files] [--no-registry]
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false;
    bool doRegistry = true;
    bool doUserData = true;
    bool doFiles = true;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = toLower(argv[i]);
            if (arg == L"--silent" || arg == L"/s") silent = true;
            else if (arg == L"--keep-config") doUserData = false;
            else if (arg == L"--keep-files") doFiles = false;
            else if (arg == L"--no-registry") doRegistry = false;
        }
        LocalFree(argv);
    }

    if (silent) {
        return executeUninstall(doRegistry, doUserData, doFiles, true) ? 0 : 1;
    }

    const wchar_t* kClassName = L"IrisUninstallerWindow";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    const UINT dpi = GetDpiForSystem();
    const int winW = scaleDpi(494, dpi);
    const int winH = scaleDpi(340, dpi);
    const int screenW = GetSystemMetrics(SM_CXSCREEN);
    const int screenH = GetSystemMetrics(SM_CYSCREEN);
    const int x = std::max(0, (screenW - winW) / 2);
    const int y = std::max(0, (screenH - winH) / 2);

    HWND hwnd = CreateWindowExW(
        0,
        kClassName,
        L"卸载 Iris 轻影",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        x, y, winW, winH,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) {
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}
