#include "update/ApplyUpdate.h"
#include "update/PortableFiles.h"
#include <windows.h>
#include <shellapi.h>
#include <memory>
#include <vector>

namespace iris::portable {
namespace {
struct Close {
    void operator()(HANDLE h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
using Handle = std::unique_ptr<void, Close>;

int report(const std::wstring& detail) {
    MessageBoxW(nullptr, detail.c_str(), L"Iris 轻影 · 更新未完成", MB_OK | MB_ICONWARNING);
    return 1;
}

enum class Started { Ready, Failed, StillStarting };

Started restart(const fs::path& stage) {
    const auto root = stage.parent_path();
    const auto host = root / L"IrisHost.exe";
    const auto name = stage.filename().wstring();
    Handle ack(CreateEventW(nullptr, TRUE, FALSE, (L"Local\\IrisReady_" + name).c_str()));
    if (!ack || GetLastError() == ERROR_ALREADY_EXISTS ||
        !SetEnvironmentVariableW(L"IRIS_FINISH_UPDATE", name.c_str())) return Started::Failed;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION process{};
    std::wstring line = L"\"" + host.wstring() + L"\"";
    if (!CreateProcessW(host.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        root.c_str(), &si, &process)) return Started::Failed;
    CloseHandle(process.hThread);
    Handle child(process.hProcess);
    HANDLE waits[]{child.get(), ack.get()};
    const DWORD status = WaitForMultipleObjects(2, waits, FALSE, 30000);
    if (status == WAIT_OBJECT_0) return Started::Failed;
    if (status == WAIT_OBJECT_0 + 1) return Started::Ready;
    return Started::StillStarting; // Never replace files under a running process.
}
} // namespace

int runUpdate(const fs::path& self) {
    const auto stage = self.parent_path();
    const auto root = stage.parent_path();
    if (!validStageName(stage.filename().wstring()) || !plainEntry(stage, true) ||
        !plainEntry(root, true) || !plainEntry(self, false)) return 1;

    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    std::vector<std::wstring> args(argv, argv + argc);
    LocalFree(argv);
    if (args.size() != 5 || args[1] != L"--apply" || args[2].empty() ||
        args[2].find_first_not_of(L"0123456789") != std::wstring::npos) return 1;
    const auto pid = wcstoul(args[2].c_str(), nullptr, 10);
    if (!pid || pid == GetCurrentProcessId()) return 1;
    Handle parent(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!parent && GetLastError() != ERROR_INVALID_PARAMETER) return report(L"无法确认原进程已退出，已停止更新。");
    if (parent) {
        DWORD code{};
        if (WaitForSingleObject(parent.get(), 60000) != WAIT_OBJECT_0 ||
            !GetExitCodeProcess(parent.get(), &code) || code != 0)
            return report(L"原程序未正常退出，未更改任何程序文件。");
    }

    Plan plan;
    std::wstring error;
    if (!prepare(stage, plan, error)) return report(error);
    const auto digest = sha256(self);
    if (std::wstring(plan.oldDigest.begin(), plan.oldDigest.end()) != args[3] ||
        std::wstring(plan.newDigest.begin(), plan.newDigest.end()) != args[4] ||
        (digest != plan.before.at(L"Uninstall.exe") && digest != plan.after.at(L"Uninstall.exe")))
        return report(L"更新前文件发生了变化，已停止更新。");

    return activate(stage, plan);
}

int activate(const fs::path& stage, const Plan& plan) {
    const auto root = stage.parent_path();
    Handle guard(CreateFileW((root / L".iris-updating").c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                             nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (guard.get() == INVALID_HANDLE_VALUE) return report(L"更新目录正被占用或不可写，已停止更新。");
    if (otherInstanceRunning(root)) return report(L"旧版程序仍在使用此目录，请先从托盘退出。");
    std::wstring error;
    if (install(stage, plan, error)) {
        const auto state = restart(stage);
        if (state == Started::Ready) {
            discard(stage, plan);
            return 0;
        }
        if (state == Started::StillStarting)
            return report(L"新版仍在启动，已保留备份。请检查程序状态。\n" + stage.wstring());
        error = L"新版启动失败。";
    }
    if (rollback(stage, plan)) {
        discard(stage, plan);
        return report(error + L"\n已还原旧版本，可重新打开 Iris。");
    }
    return report(error + L"\n无法完成回滚，已保留备份，请勿删除以下目录。\n" + stage.wstring());
}
} // namespace iris::portable
