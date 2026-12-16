# 发布脚本：编译 -> 计算 SHA256 -> 生成 latest.json -> 可选上传 GitHub Release
# 用法：
#   .\release.ps1 -Version 1.1.0 -Notes "1. 新增 GIF 导出`n2. 修复..."
#   .\release.ps1 -Upload            # 自动用 gh CLI 创建/更新 Release 并上传
# 说明：更新源为 GitHub Releases，每个版本需上传 ScreenRecorder.exe 与 latest.json。
param(
    [string]$Version = "",
    [string]$Notes = "",
    [switch]$Upload
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

# 1) 版本号：未显式传入则从 common.h 读取
if (-not $Version) {
    $h = Get-Content "src\common.h" -Raw -Encoding UTF8
    if ($h -match 'APP_VERSION_W\s+L"([0-9.]+)"') { $Version = $Matches[1] }
}
if (-not $Version) { throw "无法确定版本号，请用 -Version 指定。" }
Write-Host "==> 发布版本 $Version" -ForegroundColor Cyan

# 2) 编译（直接调用批处理，避免 cmd 代码页对中文路径的影响）
& (Join-Path $root "build.bat")
if ($LASTEXITCODE -ne 0) { throw "编译失败，已中止发布。" }

$exe = Join-Path $root "build\ScreenRecorder.exe"
if (-not (Test-Path $exe)) { throw "未找到 $exe" }

# 3) SHA256
$hash = (Get-FileHash $exe -Algorithm SHA256).Hash.ToLower()
Write-Host "SHA256: $hash" -ForegroundColor DarkGray

# 4) 更新说明：优先参数，其次 release_notes.txt
if (-not $Notes) {
    $notesFile = Join-Path $root "release_notes.txt"
    if (Test-Path $notesFile) {
        $Notes = (Get-Content $notesFile -Raw -Encoding UTF8).Trim()
    } else {
        $Notes = "版本 $Version"
    }
}

# 5) 生成 latest.json（无 BOM UTF-8，转义 JSON 特殊字符）
$notesJson = $Notes -replace '\\', '\\' -replace '"', '\"' -replace "`r?`n", '\n'
$json = "{`n  `"version`": `"$Version`",`n  `"notes`": `"$notesJson`",`n  `"sha256`": `"$hash`"`n}`n"
$jsonPath = Join-Path $root "build\latest.json"
[System.IO.File]::WriteAllText($jsonPath, $json, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "已生成 $jsonPath" -ForegroundColor Green

# 6) 可选：用 gh CLI 上传
if ($Upload) {
    $tag = "v$Version"
    Write-Host "==> 上传到 GitHub Release $tag" -ForegroundColor Cyan
    # 若 release 已存在则上传资产，否则创建
    gh release view $tag 2>$null
    if ($LASTEXITCODE -eq 0) {
        gh release upload $tag $exe $jsonPath --clobber
    } else {
        gh release create $tag $exe $jsonPath --title $tag --notes $Notes
    }
    if ($LASTEXITCODE -ne 0) { throw "gh 上传失败，请确认已 `gh auth login`。" }
    Write-Host "上传完成。" -ForegroundColor Green
} else {
    Write-Host "未上传。确认无误后可执行： .\release.ps1 -Version $Version -Upload" -ForegroundColor Yellow
}
