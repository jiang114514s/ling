# pack_win.ps1 — 把翎打包成一个「装上就能用」的 Windows 软件
#
# 产物形态（和 Python 的安装目录一个思路）：
#   ling-<版本>-win64\
#     bin\ling.exe      命令行入口（run / build / targets / test / REPL）
#     bin\lingc.exe     编译器（ling.exe 会调用它）
#     rt\               运行时库（28 个模块）
#     tests\ examples\ docs\ 上手\ README.md VERSION
#     install.ps1       把 bin\ 加进用户 PATH
#
# 为什么是这两个 exe：lingc.exe 出 AArch64 机器码，ling.exe 里内嵌了执行它的
# 解释器（src/a64vm.c），所以用户不需要 Python / qemu / WSL。
param(
    [string]$CC = "",
    [switch]$NoZip
)
$ErrorActionPreference = "Stop"
$R = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Ver = (Get-Content (Join-Path $R "VERSION") -Raw).Trim()
$Build = Join-Path $R "build"
$Dist = Join-Path $R "dist"
$Name = "ling-$Ver-win64"
$Stage = Join-Path $Dist $Name

function Resolve-CC([string]$explicit) {
    if ($explicit) { if (Test-Path $explicit) { return $explicit } }
    foreach ($n in @("tcc", "gcc", "clang")) {
        $c = Get-Command $n -ErrorAction SilentlyContinue
        if ($c) { return $c.Source }
    }
    if (Test-Path "D:\tools\tcc\tcc\tcc.exe") { return "D:\tools\tcc\tcc\tcc.exe" }
    throw "找不到 C 编译器（-CC 指定，或把 tcc 放到 PATH）"
}
$CC = Resolve-CC $CC
New-Item -ItemType Directory -Force -Path $Build, $Dist | Out-Null

Write-Host "[1/6] 编编译器 lingc.exe（版本 $Ver）"
# 注意：C 源码不能带 BOM —— tcc 会把 BOM 当成非法字符（报 stddef.h: ';' expected）。
$verSrc = "/* 由 scripts/pack_win.ps1 生成，勿手改 */`n#define LING_VERSION_STR `"$Ver`"`n#include `"../src/lingc.c`"`n"
[IO.File]::WriteAllText((Join-Path $Build "_ver.c"), $verSrc, (New-Object Text.UTF8Encoding($false)))
& $CC -o (Join-Path $Build "lingc.exe") (Join-Path $Build "_ver.c")
if ($LASTEXITCODE -ne 0) { throw "lingc 编译失败" }

Write-Host "[2/6] 编入口 ling.exe（内嵌 AArch64 解释器）"
$lingSrc = "/* 由 scripts/pack_win.ps1 生成，勿手改 */`n#define LING_VER `"$Ver`"`n#include `"../src/ling.c`"`n"
[IO.File]::WriteAllText((Join-Path $Build "_lingver.c"), $lingSrc, (New-Object Text.UTF8Encoding($false)))
& $CC -o (Join-Path $Build "ling.exe") (Join-Path $Build "_lingver.c")
if ($LASTEXITCODE -ne 0) { throw "ling 编译失败" }

Write-Host "[3/6] 组装发行目录 $Stage"
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
New-Item -ItemType Directory -Force -Path (Join-Path $Stage "bin") | Out-Null
Copy-Item (Join-Path $Build "ling.exe")  (Join-Path $Stage "bin") -Force
Copy-Item (Join-Path $Build "lingc.exe") (Join-Path $Stage "bin") -Force
foreach ($d in @("rt", "tests", "examples", "docs")) {
    $src = Join-Path $R $d
    if (Test-Path $src) { Copy-Item $src (Join-Path $Stage $d) -Recurse -Force }
}
foreach ($f in @("README.md", "VERSION", "CHANGELOG.md")) {
    $src = Join-Path $R $f
    if (Test-Path $src) { Copy-Item $src (Join-Path $Stage $f) -Force }
}
$shangshou = Join-Path (Split-Path -Parent $R) "上手"
if (Test-Path $shangshou) { Copy-Item $shangshou (Join-Path $Stage "上手") -Recurse -Force }
$manual = Join-Path (Split-Path -Parent $R) "库API手册.md"
if (Test-Path $manual) { Copy-Item $manual (Join-Path $Stage "库API手册.md") -Force }

Write-Host "[4/6] 写 install.ps1 / ling.cmd"
@'
# install.ps1 — 把 ling 的 bin 目录加进当前用户的 PATH（不需要管理员）
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$bin = Join-Path $here "bin"
$old = [Environment]::GetEnvironmentVariable("Path", "User")
if ($old -notlike "*$bin*") {
    [Environment]::SetEnvironmentVariable("Path", "$old;$bin", "User")
    Write-Host "已加入用户 PATH：$bin"
    Write-Host "重开一个终端后直接敲：ling test"
} else {
    Write-Host "PATH 里已经有：$bin"
}
Write-Host ""
Write-Host "现在就能用（当前窗口）："
Write-Host "  `$env:Path += `";$bin`""
Write-Host "  ling test"
'@ | Set-Content -Path (Join-Path $Stage "install.ps1") -Encoding UTF8
@"
@echo off
rem 不装 PATH 也能用的快捷方式：ling.cmd 程序.ling
"%~dp0bin\ling.exe" %*
"@ | Set-Content -Path (Join-Path $Stage "ling.cmd") -Encoding ASCII

Write-Host "[5/6] 发行包自检（跑 tests 的 22 个已知答案）"
$lingExe = Join-Path $Stage "bin\ling.exe"
$out = & $lingExe test 2>&1
$out | Select-Object -Last 3 | ForEach-Object { Write-Host "      $_" }
if ($LASTEXITCODE -ne 0) { throw "发行包自检失败：$($out | Select-Object -Last 1)" }

Write-Host "[6/6] 打 zip"
$zip = Join-Path $Dist "$Name.zip"
if (-not $NoZip) {
    if (Test-Path $zip) { Remove-Item -Force $zip }
    Compress-Archive -Path $Stage -DestinationPath $zip -CompressionLevel Optimal
    $mb = [math]::Round((Get-Item $zip).Length / 1MB, 2)
    Write-Host "      $zip（$mb MB）"
}
Write-Host ""
Write-Host "PACK=PASS  $Stage"
Write-Host "  用法（现在就能试）："
Write-Host "    `"$lingExe`" test"
Write-Host "    `"$lingExe`" `"$R\examples\hello.ling`""
Write-Host "    `"$lingExe`"                        # 进入交互式"
