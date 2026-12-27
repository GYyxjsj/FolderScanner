param(
    [string]$BuildDir = (Join-Path $PSScriptRoot "..\build-qt"),
    [string]$DistDir = (Join-Path $PSScriptRoot "..\dist"),
    [string]$QtBin = "",
    [switch]$SkipSourceZip
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$BuildDir = (Resolve-Path $BuildDir).Path
$binDir = Join-Path $BuildDir "bin"
$version = "1.0.4"

$required = @("FolderScannerUi.exe", "FolderScanner.dll")
foreach ($name in $required) {
    $path = Join-Path $binDir $name
    if (-not (Test-Path -LiteralPath $path)) {
        throw "Missing build artifact: $path"
    }
}

if ([string]::IsNullOrWhiteSpace($QtBin)) {
    $found = Get-Command windeployqt.exe -ErrorAction SilentlyContinue
    if ($null -eq $found) {
        throw "windeployqt.exe not found. Pass -QtBin <Qt>/6.8.3/mingw_64/bin."
    }
    $windeployqt = $found.Source
} else {
    $windeployqt = Join-Path $QtBin "windeployqt.exe"
    if (-not (Test-Path -LiteralPath $windeployqt)) {
        throw "windeployqt.exe not found: $windeployqt"
    }
}

New-Item -ItemType Directory -Path $DistDir -Force | Out-Null
$stageRoot = Join-Path $env:TEMP ("FolderScanner-stage-" + [Guid]::NewGuid().ToString("N"))
$appStage = Join-Path $stageRoot "FolderScanner-$version-win64"
New-Item -ItemType Directory -Path $appStage -Force | Out-Null

# 1. 准备运行时目录并部署 Qt / MinGW 运行时。
Copy-Item -LiteralPath (Join-Path $binDir "FolderScannerUi.exe") -Destination $appStage
Copy-Item -LiteralPath (Join-Path $binDir "FolderScanner.dll") -Destination $appStage
& $windeployqt --release --compiler-runtime --no-translations (Join-Path $appStage "FolderScannerUi.exe") | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "windeployqt failed with exit code $LASTEXITCODE"
}
Copy-Item -LiteralPath (Join-Path $root "README.md") -Destination $appStage
Copy-Item -LiteralPath (Join-Path $root "CHANGELOG.md") -Destination $appStage
Copy-Item -LiteralPath (Join-Path $root "docs") -Destination (Join-Path $appStage "docs") -Recurse

$releaseZip = Join-Path $DistDir "FolderScanner-$version-win64.zip"
if (Test-Path -LiteralPath $releaseZip) {
    Remove-Item -LiteralPath $releaseZip -Force
}
Compress-Archive -Path $appStage -DestinationPath $releaseZip -CompressionLevel Optimal
Remove-Item -LiteralPath $stageRoot -Recurse -Force

# 2. 从已提交的 Git 树导出干净源码包，不包含 build、dist、.git 与临时文件。
if (-not $SkipSourceZip) {
    $dirty = git -C $root status --porcelain
    if ($dirty) {
        Write-Warning "Working tree has uncommitted changes; source zip is exported from HEAD only."
    }
    $sourceZip = Join-Path $DistDir "FolderScanner-$version-source.zip"
    if (Test-Path -LiteralPath $sourceZip) {
        Remove-Item -LiteralPath $sourceZip -Force
    }
    git -C $root archive --format=zip --prefix="FolderScanner-$version-source/" -o $sourceZip HEAD
    if ($LASTEXITCODE -ne 0) {
        throw "git archive failed with exit code $LASTEXITCODE"
    }
}

Get-ChildItem -LiteralPath $DistDir -Filter "*.zip" |
    Select-Object Name, @{Name = "SizeMB"; Expression = { [Math]::Round($_.Length / 1MB, 2) } } |
    Format-Table -AutoSize