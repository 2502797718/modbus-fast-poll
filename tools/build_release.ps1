<#
.SYNOPSIS
    Modbus 高速抄表上位机一键构建发布：清理 -> 编译 -> windeployqt -> 绿色版 zip

.DESCRIPTION
    把打包流程串成一条命令，并在每一步加失败即停的校验（沿用 adw610_host 的打包链路）。

    与手动执行的区别：
      1. windeployqt 强制在 vcvars64 环境里跑 —— 否则它退出码 0 却什么都不拷（假成功）
      2. windeployqt 后逐个校验 7 个插件子目录，缺任何一个就判失败
      3. 构建前检测 modbus_fast_poll.exe 是否在运行（占用会 LNK1104）

.PARAMETER Fast
    跳过清理，增量构建。不传则先清空构建目录与旧发布目录（全量）。

.PARAMETER Test
    编译后运行 ctest。默认不跑。加了 -Test 会编译测试目标（不再传 -NoTools）。

.PARAMETER Verify
    打包后运行 tools/verify_release.ps1（清空 PATH 启动 5 秒自检）。默认不跑。

.PARAMETER Full
    完整版打包：**默认不产出**，加此开关才产出。

    默认（不加 -Full）是**精简版**：去掉 vc_redist.x64.exe 与 opengl32sw.dll，
    且只编主程序（跳过 tests/）。

    加 -Full 则产出完整版：含 vc_redist 与 opengl32sw，并编译全部测试目标。

.EXAMPLE
    .\tools\build_release.ps1
    精简版（默认）：全量清理 + 只编主程序 + 打包

.EXAMPLE
    .\tools\build_release.ps1 -Full
    完整版：全量清理 + 编译全部 + 打包

.EXAMPLE
    .\tools\build_release.ps1 -Fast
    精简版增量编译 + 打包

.EXAMPLE
    .\tools\build_release.ps1 -Full -Test -Verify
    完整版全量 + ctest + 绿色版自检

.NOTES
    版本号由 tools/make_release.ps1 顶部的 $AppVersion 决定。
    本脚本只负责编排，不改任何构建或打包脚本的行为。
#>
[CmdletBinding()]
param(
    [switch]$Fast,
    [switch]$Test,
    [switch]$Verify,
    [switch]$Full
)

$ErrorActionPreference = 'Stop'

# ---- 路径（相对本脚本定位，不写死用户名） ----
$RepoRoot   = Split-Path $PSScriptRoot -Parent          # modbus_fast_poll
$WorkRoot   = Join-Path (Split-Path $RepoRoot -Parent) 'work\modbus_fast_poll'
$BuildDir   = Join-Path $WorkRoot 'build'
$AppDir     = $BuildDir
$ReleaseDir = Join-Path $WorkRoot 'release'

$BuildScript   = Join-Path $RepoRoot 'build.ps1'
$ReleaseScript = Join-Path $RepoRoot 'tools\make_release.ps1'
$VerifyScript  = Join-Path $RepoRoot 'tools\verify_release.ps1'

# ---- 本机工具链 ----
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat'
$qtBin  = 'D:\Qt\6.5.3\msvc2019_64\bin'
$windeployqt = Join-Path $qtBin 'windeployqt.exe'

# windeployqt 必须产出的插件子目录（缺一个 Qt 就可能启动崩）
$pluginDirs = @('platforms', 'styles', 'imageformats', 'iconengines', 'tls', 'networkinformation', 'generic')

$script:StepNo = 0
$script:TotalSteps = 4
if ($Test)   { $script:TotalSteps++ }
if ($Verify) { $script:TotalSteps++ }

function Write-Step([string]$msg) {
    $script:StepNo++
    Write-Host ''
    Write-Host ("[$($script:StepNo)/$($script:TotalSteps)] $msg") -ForegroundColor Yellow
}

function Write-Ok([string]$msg) {
    Write-Host ("      OK  $msg") -ForegroundColor Green
}

function Write-Info([string]$msg) {
    Write-Host ("          $msg") -ForegroundColor DarkGray
}

function Fail([string]$msg, [string]$hint) {
    Write-Host ''
    Write-Host ('失败：' + $msg) -ForegroundColor Red
    if ($hint) { Write-Host ('  ' + $hint) -ForegroundColor Red }
    Write-Host ''
    exit 1
}

# ============================================================
# 前置检查：路径、工具链
# ============================================================
Write-Host '=== Modbus 高速抄表上位机一键构建发布 ===' -ForegroundColor Cyan
Write-Info ('源码根  ：' + $RepoRoot)
Write-Info ('工作根  ：' + $WorkRoot)
Write-Info ('模式    ：' + $(if ($Fast) { '增量（-Fast）' } else { '全量（先清理）' }))

foreach ($p in @($BuildScript, $ReleaseScript, $vcvars, $windeployqt)) {
    if (-not (Test-Path -LiteralPath $p)) {
        Fail ('找不到必需文件：' + $p) '请确认工具链路径与本机一致。'
    }
}

# 工作根不得位于源码内部（防止构建产物污染源码）
$repoFull = [IO.Path]::GetFullPath($RepoRoot).TrimEnd('\')
$workFull = [IO.Path]::GetFullPath($WorkRoot).TrimEnd('\')
if ($workFull -eq $repoFull -or $workFull.StartsWith($repoFull + '\', [StringComparison]::OrdinalIgnoreCase)) {
    Fail '工作目录位于源码内部，拒绝执行' '构建产物必须落在源码目录之外。'
}

# ============================================================
# 步骤 1：清理
# ============================================================
if ($Fast) {
    Write-Step '清理：跳过（-Fast 增量构建）'
} else {
    Write-Step '清理旧构建与旧发布目录'

    $running = Get-Process -Name 'modbus_fast_poll' -ErrorAction SilentlyContinue
    if ($running) {
        Fail ('modbus_fast_poll.exe 正在运行（PID ' + (($running | ForEach-Object { $_.Id }) -join ', ') + '）') `
             '请先关闭程序再重新执行，否则链接会报 LNK1104。'
    }

    foreach ($d in @($BuildDir, $ReleaseDir)) {
        if (Test-Path -LiteralPath $d) {
            Remove-Item -LiteralPath $d -Recurse -Force -ErrorAction Stop
            Write-Info ('已删除 ' + $d)
        }
    }

    # 旧 zip 一并清掉，避免新旧版本混淆交付物
    Get-ChildItem -LiteralPath $WorkRoot -Filter 'modbus_fast_poll_*.zip' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '_绿色版\.zip$' -or $_.Name -match '_精简版\.zip$' } |
        ForEach-Object {
            Remove-Item -LiteralPath $_.FullName -Force -ErrorAction Stop
            Write-Info ('已删除 ' + $_.Name)
        }
    Write-Ok '清理完成'
}

# ============================================================
# 步骤 2：编译
# ============================================================
Write-Step '编译（build.ps1）'
$buildArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $BuildScript)
if ($Test) { $buildArgs += '-Test' }
# 精简版（默认）只需主程序，跳过 tests/；加了 -Test 则必须保留测试目标
if (-not $Full -and -not $Test) { $buildArgs += '-NoTools' }

& powershell @buildArgs
if ($LASTEXITCODE -ne 0) {
    Fail ('编译失败（build.ps1 退出码 ' + $LASTEXITCODE + '）') '查看上方编译器输出定位首个 error。'
}

$exePath = Join-Path $AppDir 'modbus_fast_poll.exe'
if (-not (Test-Path -LiteralPath $exePath)) {
    Fail ('编译后找不到 ' + $exePath) '构建可能输出了别处，检查 build.ps1 的 -BuildDir。'
}
Write-Ok ('产物 ' + $exePath)

if ($Test) {
    Write-Step '单元测试：已由 build.ps1 -Test 执行'
}

# ============================================================
# 步骤 3：windeployqt
# ============================================================
Write-Step 'windeployqt 收集 Qt 依赖'

# 必须在 vcvars64 环境里执行：否则 windeployqt 找不到编译器环境，
# 退出码仍为 0 但一个 DLL 都不拷（历史踩过的假成功）。
$deployCmd = '"' + $vcvars + '" >nul 2>&1 && cd /d "' + $AppDir + '" && "' + $windeployqt + '" modbus_fast_poll.exe --release --no-translations'
$deployOut = & cmd /c $deployCmd 2>&1
$deployExit = $LASTEXITCODE

if ($deployExit -ne 0) {
    Write-Host ''
    Write-Host '--- windeployqt 输出 ---' -ForegroundColor DarkGray
    $deployOut | ForEach-Object { Write-Host ('  ' + $_) -ForegroundColor DarkGray }
    Fail ('windeployqt 失败（退出码 ' + $deployExit + '）') '检查 Qt 路径与 MSVC 环境是否匹配（msvc2019_64）。'
}

$missingPlugins = @()
foreach ($pd in $pluginDirs) {
    $pdPath = Join-Path $AppDir $pd
    if (-not (Test-Path -LiteralPath $pdPath)) {
        $missingPlugins += ($pd + '（目录缺失）')
    } else {
        $cnt = (Get-ChildItem -LiteralPath $pdPath -File -ErrorAction SilentlyContinue).Count
        if ($cnt -eq 0) { $missingPlugins += ($pd + '（目录为空）') }
    }
}
if ($missingPlugins.Count -gt 0) {
    Fail ('Qt 插件目录不完整：' + ($missingPlugins -join '、')) `
         'windeployqt 退出码正常但产物不全，通常是没有在 vcvars64 环境里执行。'
}
Write-Ok ('7 个插件目录齐全：' + ($pluginDirs -join ' '))

# ============================================================
# 步骤 4：生成绿色版 zip
# ============================================================
Write-Step '生成绿色版 zip（make_release.ps1）'
& powershell -NoProfile -ExecutionPolicy Bypass -File $ReleaseScript $(if ($Full) { '-Full' } else { '-Slim' })
if ($LASTEXITCODE -ne 0) {
    Fail ('打包失败（make_release.ps1 退出码 ' + $LASTEXITCODE + '）') '检查构建目录内容是否完整。'
}

$zipPattern = if ($Full) { 'modbus_fast_poll_v*_绿色版.zip' } else { 'modbus_fast_poll_v*_精简版.zip' }
$zipFile = Get-ChildItem -LiteralPath $WorkRoot -Filter $zipPattern -File -ErrorAction SilentlyContinue |
           Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $zipFile) {
    Fail ('未找到生成的绿色版 zip（' + $zipPattern + '）') ('预期位置：' + $WorkRoot)
}
Write-Ok ('产物 ' + $zipFile.FullName)

# ============================================================
# 步骤 5：可选自检
# ============================================================
if ($Verify) {
    Write-Step '绿色版自检（verify_release.ps1）'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $VerifyScript -ReleaseDir $ReleaseDir
    if ($LASTEXITCODE -ne 0) {
        Fail ('自检失败（verify_release.ps1 退出码 ' + $LASTEXITCODE + '）') 'zip 已生成，但清空 PATH 后无法启动，分发前必须修复。'
    }
    Write-Ok '自检通过'
}

# ============================================================
# 汇总
# ============================================================
Write-Host ''
Write-Host '=== 构建发布完成 ===' -ForegroundColor Green
$zipMB = [math]::Round($zipFile.Length / 1MB, 2)
$relFiles = Get-ChildItem -LiteralPath $ReleaseDir -Recurse -File -ErrorAction SilentlyContinue
$relMB = [math]::Round((($relFiles | Measure-Object Length -Sum).Sum) / 1MB, 2)
Write-Host ('  绿色版目录 : ' + $ReleaseDir + '  (' + $relFiles.Count + ' files, ' + $relMB + ' MB)')
Write-Host ('  交付物     : ' + $zipFile.FullName + '  (' + $zipMB + ' MB)') -ForegroundColor Green
Write-Host ''
exit 0
