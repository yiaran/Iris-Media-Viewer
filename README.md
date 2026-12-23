# Iris 轻影

> **轻便、极速、原生 C++20 + Qt 6 的 Windows 图片、视频与音频一体化播放器**

**Iris**（源自古希腊神话中象征彩虹与极速的女神）旨在彻底替代启动卡顿、编辑薄弱的系统自带图片查看器，在一个约 56 MB 的绿色免安装目录中，将**极速看图**、**高频轻编辑/打码标注**与**音视频播放**无缝整合。

---

## 核心特性

- **极速秒开与极低闲置占用**
  - 采用 **180 KB 纯 Win32 轻启动转发壳（`Iris.exe`）+ 可选轻量后台常驻宿主（`IrisHost.exe`）** 架构，配合离屏预热隐藏窗口池与共享 LRU 缓存：
    - 后台闲置自动回收工作集，物理内存占约 **0.4 MB**、CPU **0%**；
    - 首次热打开 1080p 图片仅 **47 ms**，连续热打开 4K 图片仅 **31 ms**；
    - 支持在设置中随时一键关闭后台常驻（回归零后台模式），或开启「开机延迟 12 秒静默预热」。
  - 超大冷图（> 4K）自动启用两阶段渐进解码（JPEG DCT / WIC 快速预览 → 后台无缝补齐全分辨率），多帧 GIF / 动态 WebP 首帧快显 + 后台流式帧解码，不透明图像保留 `Format_RGB32` 零拷贝通道。
- **GPU / CPU 可切换双渲染引擎**
  - **智能混合（默认）**：看图阶段采用 CPU 轻量优化画布实现秒开与超低内存；打开图片编辑工作台时按需激活 **OpenGL + GLSL 实时着色器**实现 0 延迟调色预览。
  - 也可在设置中随时手动切换为「始终 GPU 硬件加速」或「始终 CPU 兼容优化（含 2×2 Mipmap 分层与后台异步高 DPI 抗锯齿）」，立即生效无需重启。
- **丰富的图片查看与高频编辑**
  - 格式支持：JPG / PNG / BMP / WebP（含动图）/ GIF / TIFF / ICO / SVG，以及经 Windows WIC 原生通道支持 HEIC / HEIF / AVIF。
  - 查看体验：120 Hz 光标锚点阻尼平滑缩放、底部横向滚轮缩略图胶片条、EXIF 相机参数面板、动图逐帧/倍速控制条、11×11 像素放大镜与 RGB/HEX 取色器、半透明悬浮 HUD 轻提示。
  - 轻量编辑工作台：自由/固定比例裁剪、90°/任意角度实时画布旋转预览、翻转、改尺寸；亮度/对比度/饱和度/色温/灰度/反色；矩形/椭圆/箭头/画笔/网格对齐马赛克/文字标注；动态内存上限 `QUndoStack` 撤销重做栈；原图保护优先（首次覆盖二次确认、原子写入防损坏、支持格式转换与压缩质量另存）。
- **音视频播放与截图联动**
  - 基于按需懒加载的 Qt 6 Multimedia (FFmpeg 后端)（纯看图全程零加载 FFmpeg DLL），支持常见视频/音频格式、0.5x~3.0x 倍速、循环模式、同目录混合筛选播放列表、进度记忆续播、全屏 2.5 秒自动隐藏控制栏、进度条悬停时间预览与画面滚轮调音量。
  - **视频截图联动编辑**：一键截取当前视频帧直接送入内置图片编辑器裁剪打码。
- **Windows 原生集成、检查更新与一键卸载**
  - 自动适配深色/浅色双主题与 Windows 10/11 原生 DWM 深色标题栏；
  - 设置页内置**无管理员权限 `HKCU` 一键文件关联**；
  - 内置基于 GitHub Releases API 的**检查更新模块**（默认仅手动点击检查，支持查看更新日志、打开 Release 页与内置进度条下载压缩包）；
  - 附带 **215 KB 纯 Win32 零依赖一键卸载程序 `Uninstall.exe`**（安全清理后台、关联、自启、配置与程序目录，并自动保护无关用户文件）。

---

## 实测性能基准（Windows 11 x64 / MSVC 2022 Release / Qt 6.12.1）

| 测试项 | 实测结果 | 说明 |
| :--- | :---: | :--- |
| 后台常驻首次热打开（1080p PNG） | **47 ms** | 含 `Iris.exe` 启动 → 命名管道 → 预热窗口上屏 |
| 后台常驻二次热打开（4K PNG） | **31 ms** | 新开并排多窗口端到端耗时 |
| 后台闲置常驻资源占用 | **0.4 MB 物理工作集 / 0% CPU** | 托盘静默待命（可随时在设置关闭） |
| 4K (`3840×2160`) JPEG 解码 | **34 ms** | Qt 原生 `libjpeg` + `Format_RGB32` 零拷贝 |
| 5K (`5120×2880`) JPEG 两阶段预览 | **Stage 1: 32 ms / Stage 2: 57 ms** | 32 ms 先出清晰预览，后台无缝补齐 5K 原图 |
| 4K 多核 CPU 全项调色 | **23 ms** | `QtConcurrent` 行分片并行处理 |
| 绿色便携发布包总大小 | **56.2 MB** | 含 `Iris.exe` + `IrisHost.exe` + `Uninstall.exe` + Qt 6 & FFmpeg |

---

## 下载与使用

前往 [Releases 页面](https://github.com/yiaran/Iris-Media-Viewer/releases) 下载最新的便携版压缩包（`Iris_Portable_v*_win64.zip`），解压到任意目录后双击 `Iris.exe` 即可使用，无需安装；如需彻底移除，运行同目录下的 `Uninstall.exe`。

---

## 从源码构建与打包

### 环境要求
- Windows 10 / 11 (x64)
- Visual Studio 2022 (MSVC x64)
- Qt 6.12+（勾选 `Qt Multimedia`、`Qt SVG` 及 MSVC 2022 64-bit 套件）
- CMake 3.24+

### 构建与测试命令
```powershell
# 1. 配置工程（如 Qt 安装路径不同，请覆盖 CMAKE_PREFIX_PATH）
cmake --preset vs2022-x64

# 2. Release 编译（生成 Iris.exe / IrisHost.exe / Uninstall.exe / iris_tests.exe）
cmake --build --preset vs2022-release --parallel

# 3. 运行全部自动化单元测试
$env:PATH = "C:\Qt\6.12.1\msvc2022_64\bin;$env:PATH"
.\build\vs2022-x64\tests\Release\iris_tests.exe

# 4. 生成独立可运行的绿色便携发布目录 (dist/Iris_Portable)
powershell -ExecutionPolicy Bypass -File scripts\package_portable.ps1
```

> 如需配置自己的 GitHub 仓库作为默认检查更新源，只需修改 [`src/core/AppVersion.h`](src/core/AppVersion.h) 中的 `kDefaultGithubRepoSlug`（或在软件内「设置 → 关于与更新」中直接填写）。

---

## 文档目录

- [需求文档](docs/需求文档.md)
- [设计文档](docs/设计文档.md)
- [使用说明文档](docs/使用说明文档.md)

---

## 开源许可

本项目采用 **GNU General Public License v3.0 (GPL-3.0)** 开源协议，详情见 [LICENSE](LICENSE)。
