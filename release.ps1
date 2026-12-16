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

# 6) 可选：上传 Release（优先 gh CLI；未安装则用 git 凭据 + GitHub REST API）
if ($Upload) {
    $tag = "v$Version"
    Write-Host "==> 上传到 GitHub Release $tag" -ForegroundColor Cyan

    # 解析 owner/repo（优先 common.h）
    $owner = "zz88niu"; $repo = "ScreenRecorder"
    $ch = Get-Content (Join-Path $root "src\common.h") -Raw -Encoding UTF8
    if ($ch -match 'UPDATE_GITHUB_OWNER\s+"([^"]+)"') { $owner = $Matches[1] }
    if ($ch -match 'UPDATE_GITHUB_REPO\s+"([^"]+)"')  { $repo  = $Matches[1] }

    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if ($gh) {
        gh release view $tag 2>$null
        if ($LASTEXITCODE -eq 0) {
            gh release upload $tag $exe $jsonPath --clobber
        } else {
            gh release create $tag $exe $jsonPath --title $tag --notes $Notes
        }
        if ($LASTEXITCODE -ne 0) { throw "gh 上传失败，请确认已 `gh auth login`。" }
        Write-Host "上传完成（gh）。" -ForegroundColor Green
        return
    }

    # 定位 git（PATH 没有时用 VS 自带的）
    $gitCmd = "git"
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
        $vsGit = Get-ChildItem "C:\Program Files\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\TeamFoundation\Team Explorer\Git\cmd\git.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($vsGit) { $gitCmd = $vsGit.FullName }
    }

    # 从 Windows 凭据管理器取 GitHub token（不回显）
    $credOut = "protocol=https`nhost=github.com`n`n" | & $gitCmd -C $root credential fill 2>$null
    $token = ($credOut | Where-Object { $_ -like "password=*" } | Select-Object -First 1) -replace '^password=', ''
    if (-not $token) { throw "未获取到 GitHub 凭据：请先成功 git push 一次，或安装 gh 并 gh auth login。" }

    # 代理：优先本仓库 git http.proxy，其次系统 IE 代理
    $proxy = $null
    $gp = & $gitCmd -C $root config --get http.proxy 2>$null
    if ($gp) { $proxy = ($gp | Select-Object -First 1) }
    if (-not $proxy) {
        $ie = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings' -ErrorAction SilentlyContinue
        if ($ie -and $ie.ProxyEnable -and $ie.ProxyServer) {
            $seg = ($ie.ProxyServer -split ';') | Where-Object { $_ -match '^(https?=)?' } | Select-Object -First 1
            if ($seg -match '=') { $proxy = ($seg -split '=', 2)[1] } else { $proxy = $ie.ProxyServer }
            if ($proxy -and $proxy -notmatch '^https?://') { $proxy = "http://$proxy" }
        }
    }

    $headers = @{
        Authorization = "Bearer $token"
        Accept        = "application/vnd.github+json"
        "X-GitHub-Api-Version" = "2022-11-28"
    }
    $api = "https://api.github.com/repos/$owner/$repo"
    $rest = @{ Headers = $headers; ContentType = "application/json; charset=utf-8" }
    if ($proxy) { $rest.Proxy = $proxy }

    # 查找已有 Release，没有则创建
    $rel = $null
    try {
        $rel = Invoke-RestMethod @rest -Uri "$api/releases/tags/$tag" -Method Get
    } catch {
        if ($_.Exception.Response -and [int]$_.Exception.Response.StatusCode -eq 404) { $rel = $null }
        else { throw }
    }
    if (-not $rel) {
        $body = @{ tag_name = $tag; name = $tag; body = $Notes; draft = $false; prerelease = $false } | ConvertTo-Json
        $rel = Invoke-RestMethod @rest -Uri "$api/releases" -Method Post -Body ([Text.Encoding]::UTF8.GetBytes($body))
        Write-Host "已创建 Release $tag (id=$($rel.id))" -ForegroundColor Green
    } else {
        $body = @{ body = $Notes } | ConvertTo-Json
        Invoke-RestMethod @rest -Uri "$api/releases/$($rel.id)" -Method Patch -Body ([Text.Encoding]::UTF8.GetBytes($body)) | Out-Null
        Write-Host "Release 已存在，已更新说明 (id=$($rel.id))" -ForegroundColor DarkGray
    }

    # 上传资产：同名先删除，再上传
    $assets = @(
        @{ Path = $exe;       Name = "ScreenRecorder.exe"; Type = "application/octet-stream" },
        @{ Path = $jsonPath;  Name = "latest.json";        Type = "application/json" }
    )
    foreach ($a in $assets) {
        $old = $rel.assets | Where-Object { $_.name -eq $a.Name }
        if ($old) {
            Invoke-RestMethod @rest -Uri "$api/releases/assets/$($old.id)" -Method Delete | Out-Null
            Write-Host "删除旧资产 $($a.Name)" -ForegroundColor DarkGray
        }
        $bytes = [IO.File]::ReadAllBytes($a.Path)
        $up = @{ Headers = $headers; Method = "Post"; ContentType = $a.Type; Body = $bytes }
        if ($proxy) { $up.Proxy = $proxy }
        $url = "https://uploads.github.com/repos/$owner/$repo/releases/$($rel.id)/assets?name=" +
               [Uri]::EscapeDataString($a.Name)
        $uploaded = Invoke-RestMethod @up -Uri $url
        Write-Host "已上传 $($a.Name) ($($bytes.Length) bytes)" -ForegroundColor Green
    }

    Write-Host "发布完成：$($rel.html_url)" -ForegroundColor Cyan
} else {
    Write-Host "未上传。确认无误后可执行： .\release.ps1 -Version $Version -Upload" -ForegroundColor Yellow
}
