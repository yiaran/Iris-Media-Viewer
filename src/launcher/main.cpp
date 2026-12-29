#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "core/IrisRegistrySpec.h"
#include "core/HostPipe.h"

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
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

bool matchingHost(HANDLE pipe, const fs::path& hostExe) {
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &pid) || !pid) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t name[32768];
    DWORD length = static_cast<DWORD>(std::size(name));
    const bool same = QueryFullProcessImageNameW(process, 0, name, &length) &&
        CompareStringOrdinal(name, length, hostExe.c_str(), -1, TRUE) == CSTR_EQUAL;
    CloseHandle(process);
    if (same) AllowSetForegroundWindow(pid);
    return same;
}

bool tryForwardToWarmHost(const fs::path& hostExe, const std::wstring& targetAbsPath,
                          const std::wstring& renderFlag, const std::wstring& warmLogPath,
                          ULONGLONG launcherStartTickMs) {
    // The last field identifies retries from this launch, not separate double-clicks.
    const auto line = wideToUtf8(L"OPEN\t" + renderFlag + L"\t" + std::to_wstring(launcherStartTickMs) +
        L"\t" + warmLogPath + L"\t" + targetAbsPath + L"\t" + std::to_wstring(GetCurrentProcessId()) + L"\n");
    if (line.empty() || line.size() > iris::ipc::kMaxRequest) return false;

    // Waiting for a busy instance does not consume a delivery attempt. Keep
    // the cold path immediate when there is no resident host.
    const ULONGLONG busyDeadline = GetTickCount64() + 120;
    for (int attempt = 0; attempt < 2; ) {
        HANDLE pipe = CreateFileW(iris::regspec::kWarmHostPipeName, GENERIC_READ | GENERIC_WRITE,
                                  0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED |
                                  SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (GetLastError() != ERROR_PIPE_BUSY) return false;
            const auto now = GetTickCount64();
            if (now >= busyDeadline || !WaitNamedPipeW(iris::regspec::kWarmHostPipeName,
                                                       static_cast<DWORD>(busyDeadline - now))) return false;
            continue;
        }
        if (!matchingHost(pipe, hostExe)) {
            CloseHandle(pipe);
            return false;
        }
        ++attempt;
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::string ack;
        const bool ok = event && iris::ipc::send(pipe, event, line, 400) &&
                        iris::ipc::readLine(pipe, event, ack, 16, 400) && ack == "OK";
        if (event) CloseHandle(event);
        CloseHandle(pipe);
        if (ok) return true;
    }
    return false;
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
    const ULONGLONG startTickMs = iris::ipc::preciseTickMs();

    wchar_t selfBuf[32768]{};
    const auto len = GetModuleFileNameW(nullptr, selfBuf, static_cast<DWORD>(std::size(selfBuf)));
    if (!len || len >= std::size(selfBuf)) return 1;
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
            } else if (lower == L"--no-ipc" || lower == L"--background" || lower == L"--upgrade-folder" ||
                       lower == L"--help" || lower == L"-h" ||
                       lower == L"--version" || lower == L"-v") {
                bypassIpc = true;
            } else if (lower == L"--wait") {
                forwardArgs.pop_back();
                waitForHost = true;
            } else if (lower == L"--startup-log") {
                bypassIpc = true;
                waitForHost = true;
                if (i + 1 < argc) {
                    forwardArgs.push_back(argv[++i]);
                }
            } else if (lower == L"--warm-log") {
                if (i + 1 < argc) {
                    std::error_code ec;
                    const auto rawLog = std::wstring(argv[++i]);
                    const auto absoluteLog = fs::absolute(rawLog, ec);
                    warmLogPath = ec ? rawLog : absoluteLog.lexically_normal().wstring();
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
        if (tryForwardToWarmHost(hostExe, targetPath, renderFlag, warmLogPath, startTickMs)) {
            return 0;
        }
    }

    if (GetFileAttributesW((selfExe.parent_path() / L".iris-updating").c_str()) != INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(nullptr, L"正在更新 Iris，请稍后再打开文件。", L"Iris 轻影", MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    if (!warmLogPath.empty()) SetEnvironmentVariableW(L"IRIS_LAUNCH_TICK", std::to_wstring(startTickMs).c_str());
    return spawnHostProcess(hostExe, forwardArgs, waitForHost);
}
