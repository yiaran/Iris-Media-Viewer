#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "core/IrisRegistrySpec.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::wstring toLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return s;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring quoteArg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    for (wchar_t c : arg) {
        if (c == L'"') out += L"\\\"";
        else out += c;
    }
    out += L'"';
    return out;
}

// Try to forward OPEN request to an already-running warm IrisHost.exe via Named Pipe (< 1-5 ms)
bool tryForwardToWarmHost(const std::wstring& targetAbsPath,
                          const std::wstring& renderFlag,
                          const std::wstring& warmLogPath,
                          ULONGLONG launcherStartTickMs) {
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 2; ++attempt) {
        hPipe = CreateFileW(
            iris::regspec::kWarmHostPipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (hPipe != INVALID_HANDLE_VALUE) {
            break;
        }
        if (GetLastError() == ERROR_PIPE_BUSY) {
            if (!WaitNamedPipeW(iris::regspec::kWarmHostPipeName, 120)) {
                return false;
            }
        } else {
            return false;
        }
    }
    if (hPipe == INVALID_HANDLE_VALUE) {
        return false;
    }

    // Grant foreground activation permission to the warm host BEFORE it shows the window!
    ULONG serverPid = 0;
    if (GetNamedPipeServerProcessId(hPipe, &serverPid) && serverPid != 0) {
        AllowSetForegroundWindow(serverPid);
    } else {
        AllowSetForegroundWindow(ASFW_ANY);
    }

    // Protocol (single UTF-8 line):
    // OPEN\t<render:auto|cpu|gpu>\t<startTickMs>\t<warmLogPath>\t<absTargetPath>\n
    std::wstring line = L"OPEN\t" + renderFlag + L"\t" + std::to_wstring(launcherStartTickMs) +
                        L"\t" + warmLogPath + L"\t" + targetAbsPath + L"\n";
    const std::string utf8 = wideToUtf8(line);

    DWORD written = 0;
    const BOOL writeOk = WriteFile(hPipe, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    if (!writeOk || written != utf8.size()) {
        CloseHandle(hPipe);
        return false;
    }
    FlushFileBuffers(hPipe);

    // Wait briefly for tiny "OK\n" ack so we know the warm host accepted the request
    char ackBuf[16] = {};
    DWORD readBytes = 0;
    const BOOL readOk = ReadFile(hPipe, ackBuf, sizeof(ackBuf) - 1, &readBytes, nullptr);
    CloseHandle(hPipe);

    return readOk && readBytes >= 2 && ackBuf[0] == 'O' && ackBuf[1] == 'K';
}

int spawnHostProcess(const fs::path& hostExe,
                     const std::vector<std::wstring>& forwardArgs,
                     bool waitForExit) {
    std::wstring cmdLine = quoteArg(hostExe.wstring());
    for (const auto& a : forwardArgs) {
        cmdLine += L' ';
        cmdLine += quoteArg(a);
    }

    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    const BOOL ok = CreateProcessW(
        hostExe.c_str(),
        mutableCmd.data(),
        nullptr,
        nullptr,
        FALSE,
        ABOVE_NORMAL_PRIORITY_CLASS, // Short burst priority on launch; IrisHost restores NORMAL after first paint
        nullptr,
        nullptr,
        &si,
        &pi);
    if (!ok) {
        MessageBoxW(nullptr,
                    (L"无法启动主程序组件：" + hostExe.wstring()).c_str(),
                    L"Iris 轻影",
                    MB_OK | MB_ICONERROR);
        return 1;
    }

    DWORD exitCode = 0;
    if (waitForExit) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exitCode);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    const ULONGLONG startTickMs = GetTickCount64();

    wchar_t selfBuf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfBuf, MAX_PATH);
    const fs::path selfExe = fs::path(selfBuf).lexically_normal();
    const fs::path hostExe = selfExe.parent_path() / iris::regspec::kHostExeName;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool bypassIpc = false;
    bool waitForHost = false;
    std::wstring renderFlag = L"auto";
    std::wstring warmLogPath;
    std::wstring targetPath;
    std::vector<std::wstring> forwardArgs;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring raw = argv[i];
            const std::wstring lower = toLower(raw);
            forwardArgs.push_back(raw);

            if (lower == L"--cpu") {
                renderFlag = L"cpu";
            } else if (lower == L"--gpu") {
                renderFlag = L"gpu";
            } else if (lower == L"--no-ipc" || lower == L"--background" ||
                       lower == L"--help" || lower == L"-h" ||
                       lower == L"--version" || lower == L"-v") {
                bypassIpc = true;
            } else if (lower == L"--wait") {
                waitForHost = true;
            } else if (lower == L"--startup-log") {
                bypassIpc = true;
                waitForHost = true;
                if (i + 1 < argc) {
                    forwardArgs.push_back(argv[++i]);
                }
            } else if (lower == L"--warm-log") {
                if (i + 1 < argc) {
                    warmLogPath = argv[++i];
                    forwardArgs.push_back(warmLogPath);
                }
            } else if (lower == L"--delay-ms") {
                bypassIpc = true;
                if (i + 1 < argc) {
                    forwardArgs.push_back(argv[++i]);
                }
            } else if (!raw.empty() && raw[0] != L'-' && targetPath.empty()) {
                // Resolve relative paths against launcher's cwd before forwarding to warm host
                std::error_code ec;
                fs::path absP = fs::absolute(fs::path(raw), ec);
                targetPath = ec ? raw : absP.lexically_normal().wstring();
                forwardArgs.back() = targetPath;
            }
        }
        LocalFree(argv);
    }

    if (!bypassIpc) {
        if (tryForwardToWarmHost(targetPath, renderFlag, warmLogPath, startTickMs)) {
            return 0;
        }
    }

    return spawnHostProcess(hostExe, forwardArgs, waitForHost);
}
