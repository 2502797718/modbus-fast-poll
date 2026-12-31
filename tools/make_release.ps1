# 发布打包脚本
#
# 用途：从构建目录提取「只属于正式程序」的文件，组成可发布的绿色版目录，
#       并打包成 zip。只产出 zip，不再制作 exe 安装包。
#
# 用法：
#   powershell -ExecutionPolicy Bypass -File tools\make_release.ps1
#       完整版：含 vc_redist 安装包与 opengl32sw.dll，兼容性优先
#   powershell -ExecutionPolicy Bypass -File tools\make_release.ps1 -Slim
#       精简版：去掉 vc_redist 与 opengl32sw，体积优先（默认）
#
# 产物：
#   work\modbus_fast_poll\release\（绿色版目录）
#   work\modbus_fast_poll\modbus_fast_poll_v<版本>_绿色版.zip / _精简版.zip
#
# 关于 -Slim 的两项取舍（务必理解后再用）：
#   1. vc_redist.x64.exe（约 24 MB）是 VC 运行库【安装包】，不是运行时 DLL。
#      目标机器只要装过 VC++ 2015-2022 运行库就不再需要它。删掉无运行风险。
#   2. opengl32sw.dll（约 20 MB）是 Qt 的【软件 OpenGL 回退】。
#      有显卡驱动的机器用不到它；但集成显卡、虚拟机、远程桌面等无硬件加速的
#      环境缺了它会直接启动崩溃（Qt 报 "Could not find the Qt platform plugin"）。
#      确认发放目标都是独显/正常驱动机器的，才可删。

[CmdletBinding()]
param(
    [switch]$Full,
    [switch]$Slim
)

$ErrorActionPreference = 'Stop'

# -Full 与 -Slim 互斥；默认精简版。传 -Slim 与默认等价。
if ($Full -and $Slim) {
    Write-Host '错误：-Full 与 -Slim 不能同时使用。' -ForegroundColor Red
    exit 1
}
$isSlim = -not $Full

$AppVersion = '1.0.0'
$RepoRoot   = Split-Path $PSScriptRoot -Parent
$WorkDir    = Join-Path (Split-Path $RepoRoot -Parent) 'work\modbus_fast_poll'
$buildDir   = Join-Path $WorkDir 'build'
$releaseDir = Join-Path $WorkDir 'release'
$suffix     = if ($isSlim) { '_精简版' } else { '_绿色版' }
$zipFile    = Join-Path $WorkDir ('modbus_fast_poll_v' + $AppVersion + $suffix + '.zip')

if ($isSlim) {
    Write-Host '模式：精简版（默认，去掉 vc_redist 与 opengl32sw）' -ForegroundColor Yellow
} else {
    Write-Host '模式：完整版（-Full，含 vc_redist 与 opengl32sw）' -ForegroundColor Yellow
}

Write-Host '=== 1. 清理旧发布目录 ===' -ForegroundColor Cyan
if (Test-Path $releaseDir) {
    Remove-Item $releaseDir -Recurse -Force
}
New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null

# ---- 确保 Qt 依赖已就位 ----
# windeployqt 把 Qt DLL 与插件直接部署到构建目录（$buildDir）。
# 若构建目录是干净的（只编过码、没跑过 windeployqt），第 3 步会一个 DLL 都拷不到，
# 产出一个只有 exe 的空壳包。这里补上这一步，使本脚本可独立运行。
$vcvars      = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat'
$windeployqt = 'D:\Qt\6.5.3\msvc2019_64\bin\windeployqt.exe'

if (-not (Test-Path (Join-Path $buildDir 'Qt6Core.dll'))) {
    Write-Host '=== 1b. windeployqt 收集 Qt 依赖 ===' -ForegroundColor Cyan
    if (-not (Test-Path $vcvars)) {
        Write-Host ('  错误：找不到 vcvars64.bat：' + $vcvars) -ForegroundColor Red
        exit 1
    }
    if (-not (Test-Path $windeployqt)) {
        Write-Host ('  错误：找不到 windeployqt.exe：' + $windeployqt) -ForegroundColor Red
        exit 1
    }
    # 必须在 vcvars64 环境里执行，否则 windeployqt 退出码为 0 却一个 DLL 都不拷
    $deployCmd = '"' + $vcvars + '" >nul 2>&1 && cd /d "' + $buildDir + '" && "' + $windeployqt + '" modbus_fast_poll.exe --release --no-translations'
    & cmd /c $deployCmd 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) {
        Write-Host ('  windeployqt 失败（退出码 ' + $LASTEXITCODE + '）') -ForegroundColor Red
        exit 1
    }
    if (-not (Test-Path (Join-Path $buildDir 'Qt6Core.dll'))) {
        Write-Host '  windeployqt 退出码正常但未产出 Qt6Core.dll，判定为假成功' -ForegroundColor Red
        exit 1
    }
    Write-Host '  Qt 依赖已就位'
} else {
    Write-Host '=== 1b. Qt 依赖已存在，跳过 windeployqt ===' -ForegroundColor DarkGray
}

Write-Host '=== 2. 复制主程序与 CLI ===' -ForegroundColor Cyan
Copy-Item (Join-Path $buildDir 'modbus_fast_poll.exe') -Destination $releaseDir
Write-Host '  modbus_fast_poll.exe'
Copy-Item (Join-Path $buildDir 'modbus_cli.exe') -Destination $releaseDir
Write-Host '  modbus_cli.exe'

Write-Host '=== 3. 复制 Qt DLL ===' -ForegroundColor Cyan
# 只拷主程序真正链接的模块：
#   modbus_fast_poll.exe -> Qt6SerialPort / Qt6Widgets / Qt6Gui / Qt6Core
$qtDlls = @(
    'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll',
    'Qt6SerialPort.dll'
)
foreach ($d in $qtDlls) {
    $src = Join-Path $buildDir $d
    if (Test-Path $src) {
        Copy-Item $src -Destination $releaseDir
        Write-Host "  $d"
    }
}

Write-Host '=== 4. 复制 Qt 依赖 DLL ===' -ForegroundColor Cyan
# d3dcompiler_47.dll：Qt GUI 在部分系统上需要，保留（仅 4 MB）。
# opengl32sw.dll    ：软件 OpenGL 回退，20 MB。仅完整版（-Full）才拷。
$qtDeps = @('d3dcompiler_47.dll')
if (-not $isSlim) { $qtDeps += 'opengl32sw.dll' }
foreach ($d in $qtDeps) {
    $src = Join-Path $buildDir $d
    if (Test-Path $src) {
        Copy-Item $src -Destination $releaseDir
        Write-Host "  $d"
    }
}
if ($isSlim) {
    Write-Host '  （精简版：跳过 opengl32sw.dll）' -ForegroundColor Yellow
}

Write-Host '=== 5. 复制 Qt 插件目录 ===' -ForegroundColor Cyan
# 只复制正式程序实际需要的插件目录。
# 已排除（主程序不用）：iconengines/（SVG 图标）、networkinformation/（Qt6Network）。
$pluginDirs = @('platforms', 'styles', 'imageformats', 'tls', 'generic')
foreach ($pd in $pluginDirs) {
    $src = Join-Path $buildDir $pd
    if (Test-Path $src) {
        Copy-Item $src -Destination $releaseDir -Recurse
        $cnt = (Get-ChildItem (Join-Path $releaseDir $pd) -File).Count
        Write-Host "  $pd/ ($cnt files)"
    }
}
# imageformats 里的 qsvg.dll 依赖 Qt6Svg，主程序不用 SVG，单独剔除
$qsvg = Join-Path $releaseDir 'imageformats\qsvg.dll'
if (Test-Path $qsvg) {
    Remove-Item $qsvg -Force
    Write-Host '  imageformats/qsvg.dll 已剔除（依赖 Qt6Svg，本程序不用）' -ForegroundColor DarkGray
}

Write-Host '=== 6. 复制 VC 运行库（随绿色版附带，供无 VC 运行库的机器手动安装）===' -ForegroundColor Cyan
if ($isSlim) {
    Write-Host '  （精简版：跳过 vc_redist.x64.exe，目标机器需已装 VC++ 2015-2022 运行库）' -ForegroundColor Yellow
} else {
    $vcRedist = Join-Path $buildDir 'vc_redist.x64.exe'
    if (-not (Test-Path $vcRedist)) {
        # windeployqt 未设 VCINSTALLDIR 时不会把运行库放进构建目录，
        # 回退到本机 VS2019 的 redist 目录（版本号随 VS 更新变化，故用目录扫描而非写死）
        $redistRoot = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\redist\MSVC'
        $vcRedist = Get-ChildItem -Path $redistRoot -Filter 'vc_redist.x64.exe' -Recurse -ErrorAction SilentlyContinue |
                    Select-Object -First 1 -ExpandProperty FullName
    }
    if ($vcRedist -and (Test-Path $vcRedist)) {
        Copy-Item $vcRedist -Destination $releaseDir
        Write-Host ('  vc_redist.x64.exe  <- ' + $vcRedist)
    } else {
        Write-Host '  警告：未找到 vc_redist.x64.exe，绿色版将不含运行库安装包。' -ForegroundColor Yellow
    }
}

Write-Host '=== 7. 打包绿色版 zip ===' -ForegroundColor Cyan
Add-Type -AssemblyName System.IO.Compression.FileSystem
if (Test-Path $zipFile) {
    Remove-Item $zipFile -Force
}
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $releaseDir, $zipFile,
    [System.IO.Compression.CompressionLevel]::Optimal, $false
)
Write-Host ('  ' + $zipFile)

Write-Host ''
Write-Host '=== 发布目录内容 ===' -ForegroundColor Green
Get-ChildItem $releaseDir -File | Sort-Object Name | ForEach-Object {
    Write-Host ('  ' + $_.Name.PadRight(28) + ' ' + [math]::Round($_.Length/1KB, 1) + ' KB')
}
Get-ChildItem $releaseDir -Directory | ForEach-Object {
    $cnt = (Get-ChildItem $_.FullName -File).Count
    Write-Host ('  ' + ($_.Name + '/').PadRight(28) + " $cnt files")
}

$totalSize = (Get-ChildItem $releaseDir -Recurse -File | Measure-Object Length -Sum).Sum
$zipSize = (Get-Item $zipFile).Length
Write-Host ''
Write-Host ('绿色版目录: ' + [math]::Round($totalSize/1MB, 2) + ' MB') -ForegroundColor Green
Write-Host ('zip 文件  : ' + [math]::Round($zipSize/1MB, 2) + ' MB  -> ' + $zipFile) -ForegroundColor Green
