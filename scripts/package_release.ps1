param(
    [Parameter(Mandatory)][string]$PackageDir,
    [string]$BaseDir,
    [string]$UpgradeBuildDir,
    [string]$OutputDir = "$PSScriptRoot\..\dist"
)

# Package only files named by the release manifest. Never transfer user data.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

function Read-IrisPackage([string]$Root) {
    $directory = Get-Item -LiteralPath $Root
    if (!$directory.PSIsContainer -or ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Not a regular package directory: $Root"
    }
    $manifest = Join-Path $directory.FullName 'iris-payload.sha256'
    $files = @{}
    foreach ($line in Get-Content -LiteralPath $manifest) {
        if ($line -notmatch '^([A-F0-9]{64})  (Iris(host)?\.exe|Uninstall\.exe|((generic|iconengines|imageformats|multimedia|networkinformation|platforms|styles|tls)\\)?[a-z0-9_+.-]+\.dll)$') {
            throw "Invalid package manifest: $manifest"
        }
        $key = $line.Substring(66)
        $hash = $line.Substring(0,64)
        $file = Get-Item -LiteralPath (Join-Path $directory.FullName $key)
        if ($files.ContainsKey($key) -or $file.PSIsContainer -or
            (($file.Attributes -bor $file.Directory.Attributes) -band [IO.FileAttributes]::ReparsePoint) -or
            (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -cne $hash) {
            throw "Unexpected file or checksum: $key"
        }
        $files[$key] = $hash
    }
    $version = (Get-Item -LiteralPath (Join-Path $Root 'IrisHost.exe')).VersionInfo.FileVersion
    if ($version -notmatch '^\d+\.\d+\.\d+\.0$') {throw 'Invalid file version'}
    foreach ($name in 'Iris.exe','IrisHost.exe','Uninstall.exe') {
        if (!$files.ContainsKey($name) -or (Get-Item -LiteralPath (Join-Path $Root $name)).VersionInfo.FileVersion -ne $version) {
            throw 'Application version mismatch'
        }
    }
    return [PSCustomObject]@{Root=$directory.FullName;Version=([version]$version).ToString(3);Files=$files}
}

function New-IrisArchive([string]$Name, $Package, $Base) {
    $zip = Join-Path $out "$Name.zip"
    if ((Test-Path -LiteralPath $zip) -or (Test-Path -LiteralPath "$zip.sha256")) {
        throw "Output exists. Select a new -OutputDir: $zip"
    }
    $archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
    $count = 0
    try {
        $items = @($Package.Files.Keys | Sort-Object) + @('iris-payload.sha256')
        foreach ($relative in $items) {
            if ($Base -and $Base.Files.ContainsKey($relative) -and $Base.Files[$relative] -eq $Package.Files[$relative]) {continue}
            $entry = 'Iris_Portable/' + $relative.Replace('\','/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $Package.Root $relative), $entry, [IO.Compression.CompressionLevel]::Optimal)
            $count++
        }
    } finally {
        $archive.Dispose()
    }
    $hash=(Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText("$zip.sha256", "$hash  $Name.zip" + [char]10, [Text.Encoding]::ASCII)
    Write-Output "$Name.zip - $count files - $((Get-Item -LiteralPath $zip).Length) bytes - $hash"
}

$target = Read-IrisPackage $PackageDir
$base = if ($BaseDir) { Read-IrisPackage $BaseDir } else { $null }
if ($base -and ([version]$base.Version -ge [version]$target.Version)) {throw 'Expected an older base release'}
$out = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)).FullName
New-IrisArchive "Iris_Portable_v$($target.Version)_win64" $target $null
if ($base) {
    New-IrisArchive "Iris_Update_v$($base.Version)_to_v$($target.Version)_win64" $target $base
}

# Optional one-time bridge for the published 1.1.0 package. Only these
# three executables changed. A runtime/DLL update needs the full archive.
if ($UpgradeBuildDir) {
    if (!$base -or $base.Version -ne '1.1.0' -or $target.Version -ne '1.2.0' -or
        (Get-FileHash -LiteralPath (Join-Path $base.Root 'iris-payload.sha256')).Hash -ne
        '75C350DAE378C43A26D531B53341E8630A700247A0A8DB6B2E783AF14F30155A') {
        throw 'Expected original v1.1.0 -> v1.2.0'
    }
    foreach ($name in $target.Files.Keys + $base.Files.Keys) {
        if ($name -notin 'Iris.exe','IrisHost.exe','Uninstall.exe' -and
            $target.Files[$name] -ne $base.Files[$name]) {
            throw "Legacy bridge cannot replace other files: $name"
        }
    }
    $fileName = 'Iris_Upgrade_v1.1.0_to_v1.2.0_win64.exe'
    $bridge = Join-Path $out $fileName
    if ((Test-Path -LiteralPath $bridge) -or (Test-Path -LiteralPath "$bridge.sha256")) {
        throw "Output exists: $bridge"
    }
    cmake -S "$PSScriptRoot\..\tools\upgrade" -B $UpgradeBuildDir -G 'Visual Studio 17 2022' -A x64 "-DIRIS_PAYLOAD_DIR=$($target.Root)"
    if ($LASTEXITCODE) {throw 'Legacy bridge configuration failed'}
    cmake --build $UpgradeBuildDir --config Release --parallel 3 --target IrisUpgrade
    if ($LASTEXITCODE) {throw 'Legacy bridge build failed'}
    Copy-Item -LiteralPath (Join-Path $UpgradeBuildDir 'Release\IrisUpgrade.exe') -Destination $bridge
    $hash = (Get-FileHash -LiteralPath $bridge -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText("$bridge.sha256", "$hash  $fileName" + [char]10, [Text.Encoding]::ASCII)
    Write-Output "$fileName - $((Get-Item -LiteralPath $bridge).Length) bytes - $hash"
}
