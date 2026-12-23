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

if (Test-Path $OutputDir) {
    $resolvedOut = (Resolve-Path $OutputDir).Path.TrimEnd('\')
    Get-Process -Name "Iris", "IrisHost" -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -and $_.Path.StartsWith($resolvedOut, [System.StringComparison]::OrdinalIgnoreCase)
    } | ForEach-Object {
        Write-Host "[0/3] 检测到打包目录中的旧进程 $($_.Name) (PID=$($_.Id))，正在安全关闭..."
        Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Milliseconds 300
    Remove-Item -Recurse -Force $OutputDir
}
New-Item -ItemType Directory -Path $OutputDir | Out-Null

Copy-Item $launcherPath -Destination $OutputDir
Copy-Item $hostPath -Destination $OutputDir
Copy-Item $uninstallPath -Destination $OutputDir

Write-Host "[1/3] 正在运行 windeployqt 为 IrisHost.exe 收集 Qt 6 与多媒体 FFmpeg 运行时依赖..."
& $windeployqt `
    --release `
    --compiler-runtime `
    --no-translations `
    --no-system-d3d-compiler `
    --no-opengl-sw `
    --dir $OutputDir `
    (Join-Path $OutputDir "IrisHost.exe")

if ($LASTEXITCODE -ne 0) {
    throw "windeployqt 执行失败，退出码：$LASTEXITCODE"
}

if ($PortableConfig) {
    New-Item -ItemType File -Path (Join-Path $OutputDir "portable.flag") -Force | Out-Null
    Write-Host "[2/3] 已写入 portable.flag，配置将随绿色目录保存。"
} else {
    Write-Host "[2/3] 默认配置保存在 %LOCALAPPDATA%\Iris（如需完全便携配置，可在程序目录新建空文件 portable.flag）。"
}

$totalBytes = (Get-ChildItem -Path $OutputDir -Recurse -File | Measure-Object -Property Length -Sum).Sum
$totalMB = [math]::Round($totalBytes / 1MB, 1)
Write-Host "[3/3] 绿色便携版打包完成：$OutputDir（总计约 $totalMB MB，含 Iris.exe 轻启动壳 + IrisHost.exe 宿主 + Uninstall.exe）"
