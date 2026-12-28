param(
    [string]$BuildDir = "$PSScriptRoot\..\build\vs2022-x64",
    [string]$OutputDir = "$PSScriptRoot\..\dist\Iris_Portable",
    [string]$QtBinDir = "C:\Qt\6.12.1\msvc2022_64\bin",
    [switch]$PortableConfig
)

$ErrorActionPreference = "Stop"

$launcherPath = Join-Path $BuildDir "Release\Iris.exe"
$hostPath = Join-Path $BuildDir "Release\IrisHost.exe"
$uninstallPath = Join-Path $BuildDir "Release\Uninstall.exe"

foreach ($req in @($launcherPath, $hostPath, $uninstallPath)) {
    if (-not (Test-Path $req)) {
        throw "未找到 Release 构建产物：$req。请先执行 cmake --build --preset vs2022-release"
    }
}

$windeployqt = Join-Path $QtBinDir "windeployqt.exe"
if (-not (Test-Path $windeployqt)) {
    throw "未找到 windeployqt.exe：$windeployqt"
}

# Always stage next to the requested destination. Never terminate a running app or
# recursively remove an arbitrary path supplied on the command line.
$destination = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir))
if ($destination.TrimEnd('\') -eq [IO.Path]::GetPathRoot($destination).TrimEnd('\')) {
    throw "无法将磁盘根目录用作打包目录。"
}
$destination = $destination.TrimEnd('\')
$parent = [IO.Path]::GetDirectoryName($destination)
$leaf = [IO.Path]::GetFileName($destination)
if ([string]::IsNullOrWhiteSpace($leaf) -or $leaf.EndsWith('.') -or $leaf.EndsWith(' ')) {
    throw "无效的打包目录。"
}
[void][IO.Directory]::CreateDirectory($parent)
$nonce = [guid]::NewGuid().ToString('N')
$stage = Join-Path $parent ".$leaf.staging-$nonce"
$backup = Join-Path $parent "$leaf.previous-$nonce"
if (Test-Path -LiteralPath $destination) {
    $existing = Get-Item -Force -LiteralPath $destination
    if (!$existing.PSIsContainer -or ($existing.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "目标不是普通目录，已停止打包。"
    }
    if (Get-ChildItem -Force -LiteralPath $destination | Select-Object -First 1) {
        foreach ($file in @('Iris.exe','IrisHost.exe','Uninstall.exe')) {
            if (!(Test-Path -LiteralPath (Join-Path $destination $file) -PathType Leaf)) {
                throw "目标包含非发布内容，已保留原目录。请指定独立的 -OutputDir。"
            }
        }
    }
}
New-Item -ItemType Directory -Path $stage -ErrorAction Stop | Out-Null
Copy-Item -LiteralPath $launcherPath,$hostPath,$uninstallPath -Destination $stage

# Resolve the matching redistributable DLLs from the Visual Studio installation
# selected by CMake. windeployqt cannot find VCINSTALLDIR from a normal terminal.
$crt = $null
$cmakeCache = Join-Path $BuildDir 'CMakeCache.txt'
if (Test-Path -LiteralPath $cmakeCache) {
    $instance = Get-Content -LiteralPath $cmakeCache | Where-Object { $_ -like 'CMAKE_GENERATOR_INSTANCE:INTERNAL=*' } | Select-Object -First 1
    if ($instance) {
        $redist = Join-Path ($instance -split '=',2)[1] 'VC\Redist\MSVC'
        if (Test-Path -LiteralPath $redist) {
            $crt = Get-ChildItem -Path (Join-Path $redist '*\x64\Microsoft.VC*.CRT') -Directory |
                Sort-Object { [version]$_.Parent.Parent.Name } -Descending | Select-Object -First 1
        }
    }
}
$runtimeOption = if ($crt) { '--no-compiler-runtime' } else { '--compiler-runtime' }
Write-Host "[1/3] 正在运行 windeployqt 为 IrisHost.exe 收集 Qt 6 与多媒体 FFmpeg 运行时依赖..."
& $windeployqt `
    --release `
    $runtimeOption `
    --no-translations `
    --no-system-d3d-compiler `
    --no-opengl-sw `
    --dir $stage `
    (Join-Path $stage "IrisHost.exe")

if ($LASTEXITCODE -ne 0) {
    throw "windeployqt 执行失败，退出码：$LASTEXITCODE"
}

if ($crt) {
    foreach ($dll in @('msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','vcruntime140.dll','vcruntime140_1.dll')) {
        Copy-Item -LiteralPath (Join-Path $crt.FullName $dll) -Destination $stage
    }
}
if ($PortableConfig) {
    New-Item -ItemType File -Path (Join-Path $stage "portable.flag") -Force | Out-Null
    Write-Host "[2/3] 已写入 portable.flag，配置将随绿色目录保存。"
} else {
    Write-Host "[2/3] 默认配置保存在 %LOCALAPPDATA%\Iris（如需完全便携配置，可在程序目录新建空文件 portable.flag）。"
}

# A failed deployment leaves the old directory intact. Only deployed program files
# are recorded; portable.flag and IrisData are always controlled by the user.
foreach ($name in @('Iris.exe','IrisHost.exe','Uninstall.exe','Qt6Core.dll','Qt6Gui.dll',
                     'Qt6Widgets.dll','Qt6Multimedia.dll','platforms\qwindows.dll',
                     'imageformats\qjpeg.dll','multimedia\ffmpegmediaplugin.dll')) {
    $entry = Get-Item -LiteralPath (Join-Path $stage $name)
    if ($entry.PSIsContainer -or !$entry.Length) { throw "缺少必要组件 $name" }
}
$payload = Get-ChildItem -LiteralPath $stage -File -Recurse -Force | Sort-Object FullName | ForEach-Object {
    $relative = $_.FullName.Substring($stage.Length + 1)
    if ($relative -ne 'portable.flag') {
        if ($relative -notmatch '^(Iris(host)?\.exe|Uninstall\.exe|((generic|iconengines|imageformats|multimedia|networkinformation|platforms|styles|tls)\\)?[a-z0-9_+.-]+\.dll)$') {
            throw "发现未识别的发布文件 $relative，暂存目录已保留。"
        }
        $sha = [Security.Cryptography.SHA256]::Create()
        $stream = [IO.File]::OpenRead($_.FullName)
        try {
            $hash = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '')
        } finally {
            $stream.Dispose()
            $sha.Dispose()
        }
        "$hash  $relative"
    }
}
$manifest = 'iris-payload.sha256'
[IO.File]::WriteAllLines((Join-Path $stage $manifest), [string[]]$payload, [Text.Encoding]::ASCII)

$hasBackup = $false
if (Test-Path -LiteralPath $destination) {
    # Do not move a directory that contains user data, links or an active build.
    foreach ($entry in Get-ChildItem -LiteralPath $destination -Force -Recurse) {
        $relative = $entry.FullName.Substring($destination.Length + 1)
        if (($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
            ($relative -ne 'portable.flag' -and !(Test-Path -LiteralPath (Join-Path $stage $relative)))) {
            throw "目标包含额外文件或链接 $relative，原目录已保留。已验证的新包在 $stage"
        }
    }
    foreach ($process in Get-Process -Name 'Iris','IrisHost','Uninstall' -ErrorAction SilentlyContinue) {
        if ($process.Path -and [IO.Path]::GetDirectoryName($process.Path) -eq $destination) {
            throw "目标程序仍在运行，未强制关闭。已验证的新包在 $stage"
        }
    }
    [IO.Directory]::Move($destination, $backup)
    $hasBackup = $true
}
try {
    [IO.Directory]::Move($stage, $destination)
} catch {
    if ($hasBackup -and !(Test-Path -LiteralPath $destination)) {
        [IO.Directory]::Move($backup, $destination)
    }
    throw
}
if ($hasBackup) { Write-Host "已保留上一版目录 $backup" }
$OutputDir = $destination
$totalBytes = (Get-ChildItem -LiteralPath $OutputDir -Recurse -File | Measure-Object -Property Length -Sum).Sum
$totalMB = [math]::Round($totalBytes / 1MB, 1)
Write-Host "[3/3] 绿色便携版打包完成：$OutputDir（总计约 $totalMB MB，含 Iris.exe 轻启动壳 + IrisHost.exe 宿主 + Uninstall.exe）"
