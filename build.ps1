<#
.SYNOPSIS
    Modbus 高速抄表上位机构建脚本（强制源码外构建）

.DESCRIPTION
    本脚本做三件事：
      1. 保证所有构建产物永远落在源码目录（modbus_fast_poll）之外
      2. 自动加载 MSVC 环境（VS2019 x64），避免误用 PATH 上的 mingw
      3. 可选跑 ctest（-Test）

.PARAMETER BuildDir
    构建输出目录。默认 ..\work\modbus_fast_poll\build

.PARAMETER BuildType
    Release（默认）或 Debug

.PARAMETER Clean
    构建前先清空构建目录

.PARAMETER Test
    构建后自动跑 ctest

.PARAMETER Target
    只构建指定目标（如 modbus_fast_poll / test_protocol），留空则构建全部

.PARAMETER NoTools
    只编译主程序，跳过 tests/（发布打包用）。
    等价于向 CMake 传 -DMODBUS_BUILD_TESTS=OFF。

.EXAMPLE
    .\build.ps1
    .\build.ps1 -Test
    .\build.ps1 -BuildType Debug
    .\build.ps1 -Target modbus_fast_poll
    .\build.ps1 -Clean -Test
#>
[CmdletBinding()]
param(
    [string]$BuildDir,
    [ValidateSet('Release', 'Debug')]
    [string]$BuildType = 'Release',
    [switch]$Clean,
    [switch]$Test,
    [string]$Target = '',
    [switch]$NoTools
)

$ErrorActionPreference = 'Stop'

# 控制台代码页设为 UTF-8：ninja 依赖追踪能工作的前提
chcp 65001 > $null
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

# 源码目录 = 本脚本所在目录
$SourceDir = $PSScriptRoot

# 默认构建目录：源码之外的 ..\work\modbus_fast_poll\build
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path (Split-Path $SourceDir -Parent) 'work\modbus_fast_poll\build'
}

function Resolve-FullPath([string]$p) {
    return [System.IO.Path]::GetFullPath($p).TrimEnd('\', '/')
}

$SourceFull = Resolve-FullPath $SourceDir
$BuildFull = Resolve-FullPath $BuildDir

# 安全检查：构建目录不得位于源码目录内部
$insideSource = ($BuildFull -eq $SourceFull) -or
                ($BuildFull.StartsWith($SourceFull + '\', [StringComparison]::OrdinalIgnoreCase))

if ($insideSource) {
    Write-Host '拒绝执行：构建目录位于源码目录内部。' -ForegroundColor Red
    Write-Host ''
    Write-Host ('  源码目录：' + $SourceFull)
    Write-Host ('  构建目录：' + $BuildFull)
    Write-Host ''
    Write-Host '构建产物必须落在源码目录之外，否则会污染仓库。'
    Write-Host '请换一个 -BuildDir，或直接不带参数（默认用 ..\work\modbus_fast_poll\build）。'
    exit 1
}

Write-Host '=== Modbus 高速抄表上位机构建 ===' -ForegroundColor Cyan
Write-Host ('  源码目录：' + $SourceFull)
Write-Host ('  构建目录：' + $BuildFull)
Write-Host ('  构建类型：' + $BuildType)
if ($Target) { Write-Host ('  目标    ：' + $Target) }
Write-Host ''

# ---- 定位并加载 MSVC 环境 ----
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
    Write-Host ('找不到 MSVC 环境脚本：' + $vcvars) -ForegroundColor Red
    Write-Host '本项目工具链为 Qt 6.5.3 / MSVC2019，请确认 Visual Studio 2019 已安装。'
    exit 1
}

Write-Host '[1/4] 加载 MSVC 环境...' -ForegroundColor Yellow
$envDump = & cmd /c ('"' + $vcvars + '" >nul 2>&1 && set')
if ($LASTEXITCODE -ne 0) {
    Write-Host '加载 MSVC 环境失败。' -ForegroundColor Red
    exit 1
}
foreach ($line in $envDump) {
    $idx = $line.IndexOf('=')
    if ($idx -gt 0) {
        $name = $line.Substring(0, $idx)
        $value = $line.Substring($idx + 1)
        Set-Item -Path ('env:' + $name) -Value $value -ErrorAction SilentlyContinue
    }
}

$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) {
    Write-Host 'MSVC 环境中找不到 cl.exe。' -ForegroundColor Red
    exit 1
}
Write-Host ('      编译器：' + $cl.Source) -ForegroundColor DarkGray

# ---- 清理 ----
if ($Clean -and (Test-Path $BuildFull)) {
    Write-Host '[2/4] 清理构建目录...' -ForegroundColor Yellow
    Remove-Item -Recurse -Force $BuildFull
}

# ---- 配置 ----
$cacheFile = Join-Path $BuildFull 'CMakeCache.txt'
$testsValue = if ($NoTools) { 'OFF' } else { 'ON' }
$needConfigure = -not (Test-Path $cacheFile)

# ADW610_HOST 同款逻辑：option 值存在 cache 里，不显式传 -D 会沿用旧值，
# 导致「加了 -NoTools 却照样编测试」的静默失效。
if (-not $needConfigure) {
    $cachedTests = Select-String -Path $cacheFile -Pattern '^MODBUS_BUILD_TESTS:BOOL=(ON|OFF)$' |
                   Select-Object -First 1
    $cachedValue = if ($cachedTests) { $cachedTests.Matches[0].Groups[1].Value } else { 'ON' }
    if ($cachedValue -ne $testsValue) {
        Write-Host ('[2/4] MODBUS_BUILD_TESTS 由 ' + $cachedValue + ' 改为 ' + $testsValue + '，重新配置...') -ForegroundColor Yellow
        $needConfigure = $true
    }
}

if ($needConfigure) {
    Write-Host '[2/4] CMake 配置...' -ForegroundColor Yellow
    & cmake -S $SourceFull -B $BuildFull -G Ninja ('-DCMAKE_BUILD_TYPE=' + $BuildType) ('-DMODBUS_BUILD_TESTS=' + $testsValue) '-DCMAKE_PREFIX_PATH=D:/Qt/6.5.3/msvc2019_64'
    if ($LASTEXITCODE -ne 0) {
        Write-Host ('CMake 配置失败（exit ' + $LASTEXITCODE + '）') -ForegroundColor Red
        exit $LASTEXITCODE
    }
} else {
    Write-Host '[2/4] 构建目录已配置，跳过 CMake 配置' -ForegroundColor DarkGray
}
if ($NoTools) {
    Write-Host '      仅构建主程序（跳过 tests/）' -ForegroundColor DarkGray
}

# ---- 编译 ----
Write-Host '[3/4] 编译...' -ForegroundColor Yellow
if ($Target) {
    & cmake --build $BuildFull --target $Target
} else {
    & cmake --build $BuildFull
}
if ($LASTEXITCODE -ne 0) {
    Write-Host ('编译失败（exit ' + $LASTEXITCODE + '）') -ForegroundColor Red
    exit $LASTEXITCODE
}

# ---- 测试 ----
if ($Test) {
    Write-Host '[4/4] 运行 ctest...' -ForegroundColor Yellow
    & ctest --test-dir $BuildFull --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        Write-Host ('测试失败（exit ' + $LASTEXITCODE + '）') -ForegroundColor Red
        exit $LASTEXITCODE
    }
} else {
    Write-Host '[4/4] 跳过测试（加 -Test 可运行）' -ForegroundColor DarkGray
}

# ---- 验证：源码目录内不应出现构建产物 ----
$pollutants = @('CMakeCache.txt', 'CMakeFiles', 'cmake_install.cmake', 'build.ninja', '.ninja_deps')
$found = @()
foreach ($p in $pollutants) {
    if (Test-Path (Join-Path $SourceFull $p)) { $found += $p }
}
if ($found.Count -gt 0) {
    Write-Host ('警告：源码目录内发现构建产物：' + ($found -join ', ')) -ForegroundColor Yellow
    Write-Host '这说明曾经发生过 in-source 构建，请手动清理后再提交。'
    exit 2
}

Write-Host ''
Write-Host '=== 构建成功，源码目录干净 ===' -ForegroundColor Green
Write-Host ('  产物位置：' + $BuildFull)
