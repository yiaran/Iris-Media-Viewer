# Iris 轻影

Iris 是一款面向 Windows 10 / 11 x64 的轻量图片查看器，也能播放视频和音频。使用 C++20 和 Qt 6 开发，解压后即可运行。看图时可以快速翻页、裁剪、调色和打码，播放视频时可以截取当前帧继续编辑。

**[下载最新便携版](https://github.com/yiaran/Iris-Media-Viewer/releases/latest)** · [更新日志](CHANGELOG.md) · [使用说明和快捷键](docs/使用说明文档.md)

## 从 v1.0.0 升级

保存编辑并从托盘彻底退出旧版。下载 `Iris_Portable_v1.1.0_win64.zip`，解压到独立目录后运行 `Iris.exe`。默认沿用当前 Windows 用户的设置和续播记录。使用便携配置的用户请先复制旧目录的 `portable.flag` 和 `IrisData`。如果使用了文件关联，请在新目录的「设置 → 系统集成」重新注册。

## 主要功能

- **快速看图**　使用轻量的 Win32 启动器和可选常驻的后台宿主。图片在后台解码，快速翻页时取消过期请求。大尺寸 JPEG 等格式按需显示预览，PNG 直接解码原图。
- **目录浏览**　播放列表和胶片条共用目录索引，支持按类型筛选和文件名搜索。可打开多个窗口并排查看。GIF 和动态 WebP 支持暂停、逐帧和倍速播放。
- **渲染与格式**　默认用 CPU 看图，编辑时按需启用 OpenGL，也可单独选择 CPU 或 GPU。支持 JPEG、PNG、BMP、WebP、GIF、TIFF、ICO、SVG 等格式。HEIC、HEIF 和 AVIF 支持取决于 Windows 安装的解码器。
- **编辑与原图保护**　可裁剪、旋转、调整尺寸和颜色、取色、绘制标注及马赛克。原图尚未就绪时预览只读。动图可另存单帧，保存前会检查原文件变化。
- **音视频播放**　按需加载 Qt Multimedia 播放器，支持倍速、循环、断点续播、全屏控制和视频截图编辑。
- **系统集成**　支持深浅主题、当前用户文件关联、检查 GitHub 更新和按清单卸载。默认手动检查更新。

## v1.1.0 性能对照

同一台 Windows 11 x64 电脑，MSVC 2022 Release、Qt 6.12.1、CPU 离屏绘制，使用相同的合成素材。

| 场景与指标 | v1.0.0 | v1.1.0 |
| --- | ---: | ---: |
| 一万张小图，同时展开列表和胶片条，进程峰值提交内存 | 210.3 MiB | **17.0 MiB** |
| 高细节 5K 透明 PNG，完整图像绘制中位数 | 489.5 ms | **244.6 ms** |
| 4K JPEG 连续翻页，从按键到绘制完成 P95 | 3.63 ms | **1.76 ms** |
| 4K JPEG 清空主缓存后翻页，中位数 | 32.60 ms | **32.63 ms** |

连续翻页和透明 PNG 的改善最明显，清空缓存后打开新的 4K JPEG 用时基本持平。离屏绘制不含显示器刷新时间。[完整数据、Windows 原生桌面对照与测试方法](docs/性能测试-v1.1.0.md)

v1.1.0 压缩包约 24.8 MiB，解压后约 57.5 MiB，包含 Qt、FFmpeg 和所需的 MSVC 运行库。下载后可用 PowerShell 运行 `Get-FileHash .\Iris_Portable_v1.1.0_win64.zip -Algorithm SHA256`，与发布页的 `.sha256` 文件核对。

## 从源码构建与打包

### 环境要求
- Windows 10 / 11 (x64)
- Visual Studio 2022 (MSVC x64)
- Qt 6.12+（勾选 `Qt Multimedia`、`Qt SVG` 及 MSVC 2022 64-bit 套件）
- CMake 3.25+（使用仓库自带的预设文件）

### 构建与测试命令
```powershell
# 1. 配置工程（如 Qt 安装路径不同，请覆盖 CMAKE_PREFIX_PATH）
cmake --preset vs2022-x64

# 2. 编译 Release 版本和三组测试
cmake --build --preset vs2022-release --parallel

# 3. 运行核心、窗口与播放、卸载三组测试
$env:PATH = "C:\Qt\6.12.1\msvc2022_64\bin;$env:PATH"
ctest --preset test-release

# 4. 生成独立可运行的绿色便携发布目录 (dist/Iris_Portable)
powershell -ExecutionPolicy Bypass -File scripts\package_portable.ps1

# 5. 可选，另行构建性能测试工具，不会打进发布包
cmake --build --preset vs2022-release --target iris_viewer_bench
```

如需默认在程序目录保存配置，打包时加上 `-PortableConfig`。使用不同的 Qt 安装路径时，同时调整 `CMAKE_PREFIX_PATH`、测试环境的 `PATH` 和打包脚本的 `-QtBinDir`。

检查更新的默认仓库可在 [`src/core/AppVersion.h`](src/core/AppVersion.h) 中修改 `kDefaultGithubRepoSlug`，也可在「设置 → 关于与更新」中填写。

---

## 文档目录

- [需求文档](docs/需求文档.md)
- [设计文档](docs/设计文档.md)
- [使用说明文档](docs/使用说明文档.md)

---

## 开源许可

本项目采用 **GNU General Public License v3.0 (GPL-3.0)** 开源协议，详情见 [LICENSE](LICENSE)。
