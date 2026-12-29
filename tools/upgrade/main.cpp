#include "Bridge.h"
#include <shobjidl.h>
#include <wrl/client.h>

namespace {
std::filesystem::path selectInstallation() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dialog.GetAddressOf())))) return {};
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT);
    dialog->SetTitle(L"先退出旧版，再选择 Iris v1.1.0 中包含 Iris.exe 的文件夹");
    dialog->SetOkButtonLabel(L"选择旧版目录");
    ComPtr<IShellItem> folder;
    PWSTR path = nullptr;
    if (FAILED(dialog->Show(nullptr)) || FAILED(dialog->GetResult(folder.GetAddressOf())) ||
        FAILED(folder->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
    std::filesystem::path result(path);
    CoTaskMemFree(path);
    return result;
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    const auto root = selectInstallation();
    CoUninitialize();
    if (root.empty()) return 0;
    const auto prompt = L"将以下目录从 Iris v1.1.0 原地升级到 v1.2.0，并启动新版？\n\n" +
        root.wstring() + L"\n\n保留设置、播放记录和个人文件。请先关闭旧版及托盘进程。";
    if (MessageBoxW(nullptr, prompt.c_str(), L"Iris 轻影 · 覆盖更新",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return 0;
    std::wstring error;
    const int result = iris::portable::upgradeLegacy(instance, root, error);
    if (result && !error.empty())
        MessageBoxW(nullptr, error.c_str(), L"Iris 轻影 · 升级未完成", MB_OK | MB_ICONWARNING);
    return result;
}
