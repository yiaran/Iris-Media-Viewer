# Iris 轻影

Iris 是一款面向 Windows 10 / 11 x64 的轻量图片查看器，也能播放视频和音频。使用 C++20 和 Qt 6 开发，解压后即可运行。看图时可以快速翻页、裁剪、调色和打码，播放视频时可以截取当前帧继续编辑。

**[下载最新便携版](https://github.com/yiaran/Iris-Media-Viewer/releases/latest)** · [更新日志](CHANGELOG.md) · [使用说明和快捷键](docs/使用说明文档.md)

## v1.2.0 下载与升级

| 当前版本 | 推荐操作 |
| --- | --- |
| 首次使用 | [下载完整便携包（24.92 MiB）](https://github.com/yiaran/Iris-Media-Viewer/releases/download/v1.2.0/Iris_Portable_v1.2.0_win64.zip)。解压后运行 `Iris_Portable\Iris.exe`。 |
| 官方 v1.1.0 | [下载覆盖升级工具（1.86 MiB）](https://github.com/yiaran/Iris-Media-Viewer/releases/download/v1.2.0/Iris_Upgrade_v1.1.0_to_v1.2.0_win64.exe)。保存修改，从托盘彻底退出 Iris，选择旧版 `Iris.exe` 所在的文件夹，确认后原地升级。 |
| 已升级到 v1.2.0 | 后续有更高版本时选择 **更多 → 检查更新 → 下载并更新**。优先使用适用的增量包，校验通过后询问是否重启。自动检查默认关闭。 |
| v1.0.0、清单丢失或程序组件已改动 | 保留原目录，将完整便携包解压到新目录。使用便携配置时，请在首次运行前复制旧目录的 `portable.flag` 和 `IrisData`。 |

原地升级会保留设置、播放记录、个人文件和程序路径。官方 v1.1.0 自带的更新窗口只能下载完整包，首次原地升级请使用上表中的独立工具。`Iris_Update_*.zip` 是供程序使用的增量包，请勿手动解压覆盖。

需要独立试用时，在首次运行前于 `Iris.exe` 旁新建空文件 `portable.flag`，设置和播放记录会保存在同目录的 `IrisData`。[使用说明](docs/使用说明文档.md) · [版本附件与 SHA-256 校验文件](https://github.com/yiaran/Iris-Media-Viewer/releases/tag/v1.2.0)

## 主要功能

- **快速看图**　使用轻量的 Win32 启动器和可选常驻的后台宿主。图片在后台解码，快速翻页时取消过期请求。大尺寸 JPEG 等格式按需显示预览，PNG 直接解码原图。
- **目录浏览**　播放列表和胶片条共用目录索引，支持按类型筛选和文件名搜索。按 `V` 锁定切图时的缩放与相对中心位置。可打开多个窗口并排查看。GIF 和动态 WebP 支持暂停、逐帧和倍速播放。
- **渲染与格式**　默认用 CPU 看图，编辑时按需启用 OpenGL，也可单独选择 CPU 或 GPU。支持 JPEG、PNG、BMP、WebP、GIF、TIFF、ICO、SVG 等格式。HEIC、HEIF 和 AVIF 支持取决于 Windows 安装的解码器。
- **编辑与原图保护**　可裁剪、旋转、调整尺寸和颜色、取色、绘制标注及马赛克。原图尚未就绪时预览只读。动图可另存单帧，保存前会检查原文件变化。
- **音视频播放**　按需加载 Qt Multimedia 播放器，支持倍速、循环、断点续播、全屏浮层控制和视频截图编辑。截图后可返回原播放位置。
- **系统集成**　支持深浅主题、当前用户文件关联、检查 GitHub 更新和按清单卸载。默认手动检查更新。

## v1.2.0 性能对照

在同一台 Windows 11 x64 电脑上，使用 Qt 6.12.1、CPU 画布和相同的合成素材。表中耗时均为中位数。

| 测试场景 | v1.1.0 | v1.2.0 |
| --- | ---: | ---: |
| Windows 原生桌面，4K JPEG 首图 | 542.0 ms | 185.5 ms |
| Windows 原生桌面，5K JPEG 首图预览 | 517.5 ms | 205.5 ms |
| 离屏绘制，4K JPEG 三图轮换 | 1.38 ms | 1.34 ms |
| 离屏绘制，一万张小图，列表与胶片条同时打开后切图 | 0.86 ms | 0.84 ms |

原生首图数据来自两个便携包各 20 次新进程测试，从创建 Qt 应用前计时，不包含系统创建进程和显示器刷新。离屏测试只测应用内绘制。不同硬件和素材的结果会有差异。[完整数据与测试方法](docs/性能测试-v1.2.0.md) · [v1.1.0 历史数据](docs/性能测试-v1.1.0.md)

完整便携包解压后约 57.68 MiB，包含 Qt、FFmpeg 和所需的 MSVC 运行库。可运行 `Get-FileHash .\Iris_Portable_v1.2.0_win64.zip -Algorithm SHA256`，与发布页同名的 `.sha256` 文件核对。

## 从源码构建与打包

### 环境要求
- Windows 10 / 11 (x64)
- Visual Studio 2022 (MSVC x64)
- Qt 6.12+（勾选 `Qt Multimedia`、`Qt SVG` 及 MSVC 2022 64-bit 套件，更新模块还需要与 Qt 匹配的 `Qt6::CorePrivate` 头文件）
- CMake 3.25+（使用仓库自带的预设文件）

### 构建与测试命令
```powershell
# 1. 配置工程（如 Qt 安装路径不同，请覆盖 CMAKE_PREFIX_PATH）
cmake --preset vs2022-x64

# 2. 编译 Release 版本和五组测试
cmake --build --preset vs2022-release --parallel

# 3. 运行核心、状态存储、窗口与播放、覆盖更新、卸载五组测试
$env:PATH = "C:\Qt\6.12.1\msvc2022_64\bin;$env:PATH"
ctest --preset test-release

# 4. 生成独立可运行的绿色便携发布目录 (dist/Iris_Portable)
powershell -ExecutionPolicy Bypass -File scripts\package_portable.ps1

# 5. 可选，另行构建性能测试工具，不会打进发布包
cmake --build --preset vs2022-release --target iris_viewer_bench iris_update_probe iris_native_tests
```

如需默认在程序目录保存配置，打包时加上 `-PortableConfig`。使用不同的 Qt 安装路径时，同时调整 `CMAKE_PREFIX_PATH`、测试环境的 `PATH` 和打包脚本的 `-QtBinDir`。

生成完整包和增量包时，分别向 [打包脚本](scripts/package_release.ps1) 提供已校验的新版和旧版程序目录。省略 `-BaseDir` 只生成完整包。仅从官方 v1.1.0 过渡到 v1.2.0 时需要额外的 `-UpgradeBuildDir`。

```powershell
.\scripts\package_release.ps1 -PackageDir .\dist\Iris_Portable -BaseDir .\dist\v1.1.0\Iris_Portable -OutputDir .\dist\archives -UpgradeBuildDir .\build\upgrade
```

检查更新的默认仓库可在 [`src/core/AppVersion.h`](src/core/AppVersion.h) 中修改 `kDefaultGithubRepoSlug`，也可在「设置 → 关于与更新」中填写。自定义仓库只允许手动下载。覆盖更新还会验证官方发布地址、版本号、大小、SHA-256 和程序文件清单。

---

## 文档目录

- [需求文档](docs/需求文档.md)
- [设计文档](docs/设计文档.md)
- [使用说明文档](docs/使用说明文档.md)
- [v1.2.0 测试记录](docs/性能测试-v1.2.0.md)

---

## 开源许可

本项目采用 **GNU General Public License v3.0 (GPL-3.0)** 开源协议，详情见 [LICENSE](LICENSE)。
