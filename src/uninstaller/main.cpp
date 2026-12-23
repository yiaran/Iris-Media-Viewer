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
    fs::path localAppDataIris;
    bool busy = false;
    bool selfDeleteScheduled = false;
};

AppState g_state;

std::wstring toLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return s;
}

bool startsWithCaseInsensitive(const std::wstring& str, const std::wstring& prefix) {
    if (str.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::towlower(str[i]) != std::towlower(prefix[i])) return false;
    }
    return true;
}

bool endsWithCaseInsensitive(const std::wstring& str, const std::wstring& suffix) {
    if (str.size() < suffix.size()) return false;
    const size_t off = str.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::towlower(str[off + i]) != std::towlower(suffix[i])) return false;
    }
    return true;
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

// Strict whitelist of files & subdirectories belonging solely to Iris portable deployment
bool isKnownIrisPayloadEntry(const fs::directory_entry& entry) {
    const std::wstring name = toLower(entry.path().filename().wstring());
    if (entry.is_directory()) {
        static const wchar_t* kKnownDirs[] = {
            L"irisdata", L"generic", L"iconengines", L"imageformats",
            L"multimedia", L"networkinformation", L"platforms", L"styles",
            L"tls", L"translations"
        };
        for (const wchar_t* d : kKnownDirs) {
            if (name == d) return true;
        }
        return false;
    }

    static const wchar_t* kExactFiles[] = {
        L"iris.exe", L"irishost.exe", L"uninstall.exe", L"portable.flag",
        L"opengl32sw.dll", L"d3dcompiler_47.dll", L"dxcompiler.dll", L"dxil.dll"
    };
    for (const wchar_t* f : kExactFiles) {
        if (name == f) return true;
    }

    if (endsWithCaseInsensitive(name, L".dll")) {
        static const wchar_t* kDllPrefixes[] = {
            L"qt6", L"avcodec-", L"avformat-", L"avutil-",
            L"swresample-", L"swscale-", L"vcruntime", L"msvcp",
            L"concrt", L"vccorlib", L"libgcc_", L"libstdc++", L"libwinpthread"
        };
        for (const wchar_t* pref : kDllPrefixes) {
            if (startsWithCaseInsensitive(name, pref)) return true;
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
    if (winPid == data->pid && IsWindowVisible(hwnd)) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

void closeRunningIrisProcesses() {
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const std::wstring exeLower = toLower(pe.szExeFile);
            if (exeLower == L"iris.exe" || exeLower == L"irishost.exe") {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (pids.empty()) return;

    // 1. Ask all Iris windows to close cleanly first
    for (DWORD pid : pids) {
        EnumCloseData data{pid};
        EnumWindows(closeWindowByPidProc, reinterpret_cast<LPARAM>(&data));
    }

    // 2. Wait up to 1.5s, then terminate any remaining locked instance
    for (DWORD pid : pids) {
        HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        if (!hProc) continue;
        if (WaitForSingleObject(hProc, 1500) == WAIT_TIMEOUT) {
            TerminateProcess(hProc, 0);
            WaitForSingleObject(hProc, 1500);
        }
        CloseHandle(hProc);
    }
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

void cleanRegistryAssociations() {
    auto cleanExtList = [](const auto& exts) {
        for (const wchar_t* ext : exts) {
            const std::wstring key = std::wstring(L"Software\\Classes\\.") + ext + L"\\OpenWithProgids";
            deleteRegValueQuiet(HKEY_CURRENT_USER, key, iris::regspec::kProgIdImage);
            deleteRegValueQuiet(HKEY_CURRENT_USER, key, iris::regspec::kProgIdVideo);
            deleteRegValueQuiet(HKEY_CURRENT_USER, key, iris::regspec::kProgIdAudio);
        }
    };
    cleanExtList(iris::regspec::kImageExtensions);
    cleanExtList(iris::regspec::kVideoExtensions);
    cleanExtList(iris::regspec::kAudioExtensions);

    deleteRegTreeQuiet(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + iris::regspec::kProgIdImage);
    deleteRegTreeQuiet(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + iris::regspec::kProgIdVideo);
    deleteRegTreeQuiet(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + iris::regspec::kProgIdAudio);
    deleteRegTreeQuiet(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\Iris.exe");
    deleteRegTreeQuiet(HKEY_CURRENT_USER, L"Software\\Iris");
    deleteRegTreeQuiet(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Iris");
    deleteRegValueQuiet(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", iris::regspec::kRegisteredAppName);
    deleteRegValueQuiet(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", iris::regspec::kAutoStartValueName);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

void cleanUserData(const fs::path& appDir, const fs::path& localAppDataIris) {
    std::error_code ec;
    if (!localAppDataIris.empty() && fs::exists(localAppDataIris, ec)) {
        fs::remove_all(localAppDataIris, ec);
    }
    ec.clear();
    const fs::path portableData = appDir / L"IrisData";
    if (fs::exists(portableData, ec)) {
        fs::remove_all(portableData, ec);
    }
    ec.clear();
    const fs::path portableFlag = appDir / L"portable.flag";
    if (fs::exists(portableFlag, ec)) {
        fs::remove(portableFlag, ec);
    }
}

struct FileCleanupResult {
    bool canRemoveWholeDir = false;
    bool hadUnrelatedFiles = false;
    int removedCount = 0;
};

FileCleanupResult cleanProgramFiles(const fs::path& appDir, const fs::path& selfExe) {
    FileCleanupResult res;
    std::error_code ec;
    if (!fs::exists(appDir, ec)) {
        return res;
    }

    const bool protectedDir = isProtectedSystemOrUserRoot(appDir);
    bool hasUnrelated = false;

    std::vector<fs::path> toDeleteNow;
    for (const auto& entry : fs::directory_iterator(appDir, ec)) {
        if (samePathInsensitive(entry.path(), selfExe)) {
            continue; // Self-deleted right after exit
        }
        if (isKnownIrisPayloadEntry(entry)) {
            toDeleteNow.push_back(entry.path());
        } else {
            hasUnrelated = true;
        }
    }

    for (const fs::path& target : toDeleteNow) {
        std::error_code delEc;
        if (fs::is_directory(target, delEc)) {
            fs::remove_all(target, delEc);
        } else {
            fs::remove(target, delEc);
        }
        if (!delEc) {
            ++res.removedCount;
        }
    }

    res.hadUnrelatedFiles = hasUnrelated || protectedDir;
    res.canRemoveWholeDir = !protectedDir && !hasUnrelated;
    return res;
}

void scheduleSelfCleanup(const fs::path& selfExe, const fs::path& appDir, bool removeWholeDir) {
    wchar_t tempBuf[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempBuf);

    // Run hidden cmd.exe from %TEMP% so working directory does not lock appDir
    std::wstring cmdLine;
    if (removeWholeDir) {
        cmdLine = L"cmd.exe /C ping 127.0.0.1 -n 2 >nul & del /F /Q \"" + selfExe.wstring() +
                  L"\" >nul 2>&1 & rmdir /S /Q \"" + appDir.wstring() + L"\" >nul 2>&1";
    } else {
        cmdLine = L"cmd.exe /C ping 127.0.0.1 -n 2 >nul & del /F /Q \"" + selfExe.wstring() +
                  L"\" >nul 2>&1";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    if (CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr,
                       tempBuf[0] ? tempBuf : nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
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
    if (!silent) {
        setStatusUi(L"正在检查并关闭运行中的 Iris 进程...", 15);
    }
    closeRunningIrisProcesses();

    if (doRegistry) {
        if (!silent) setStatusUi(L"正在清理 Windows 文件关联与「打开方式」注册表...", 40);
        cleanRegistryAssociations();
    }

    if (doUserData) {
        if (!silent) setStatusUi(L"正在清理用户配置与播放进度记忆...", 65);
        cleanUserData(g_state.appDir, g_state.localAppDataIris);
    }

    FileCleanupResult fileRes;
    if (doProgramFiles) {
        if (!silent) setStatusUi(L"正在移除 Iris 程序文件与运行时组件...", 88);
        fileRes = cleanProgramFiles(g_state.appDir, g_state.selfExe);
        g_state.selfDeleteScheduled = true;
    }

    if (!silent) {
        setStatusUi(L"卸载清理完成！", 100);
        std::wstring msg = L"Iris 轻影 已完成卸载清理。";
        if (doProgramFiles) {
            if (fileRes.hadUnrelatedFiles) {
                msg += L"\n\n提示：检测到所在目录包含非 Iris 文件（或为系统/桌面目录），已仅安全清理 Iris 自身文件，完整保留了你的其他文件。";
            } else {
                msg += L"\n\n点击「确定」后，本卸载程序与程序目录将被彻底移除。";
            }
        }
        MessageBoxW(g_state.hwnd, msg.c_str(), L"卸载完成 — Iris 轻影", MB_OK | MB_ICONINFORMATION);
    }

    if (doProgramFiles) {
        scheduleSelfCleanup(g_state.selfExe, g_state.appDir, fileRes.canRemoveWholeDir);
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
    if (doUserData) confirm += L"\n• 删除用户配置与续播记录 (" + g_state.localAppDataIris.wstring() + L")";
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
            0, L"BUTTON", L"清理用户配置与音视频播放进度记录（%LOCALAPPDATA%\\Iris）",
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

    wchar_t exeBuf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    g_state.selfExe = fs::path(exeBuf).lexically_normal();
    g_state.appDir = g_state.selfExe.parent_path();

    const fs::path localAppData = getKnownFolderPath(FOLDERID_LocalAppData);
    if (!localAppData.empty()) {
        g_state.localAppDataIris = localAppData / L"Iris";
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
        executeUninstall(doRegistry, doUserData, doFiles, true);
        return 0;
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
