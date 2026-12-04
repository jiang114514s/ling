# build_win.ps1 — 在 Windows 宿主上编出 lingc.exe（交叉编译器）
#
# 背景：lingc 的产物是 AArch64（ELF / Mach-O / PE-ARM64），所以 Windows/x86-64
# 上的 lingc.exe 只能「编」，不能「当场跑产物」。能编就是有意义的：容器结构
# 校验（tools/bin_check.py）、文档代码块门禁（tools/doc_check.py）、后端契约
# （tools/api_check.py）全都能在这台机器上真跑。
#
# 编译器源码不用动 —— src/lingc.c 里有自带的宿主移植层（搜 LING_HOST_SELFEXEC）：
#   · <unistd.h>/<sys/wait.h>/<sys/mman.h> 换成 <io.h>/<direct.h>/<process.h>
#   · strtok_r / strtoull / chmod 各自补 shim
#   · fopen 走 UTF-16（否则 rt/common/手机.ling 这种中文模块名「文件在也说找不到」）
#   · --exec / --run 两条「在本机跑产物」的路关掉
#
# 用法：
#   pwsh -File scripts/build_win.ps1                 # 用 PATH 里的 tcc/gcc/clang
#   pwsh -File scripts/build_win.ps1 -CC D:\tools\tcc\tcc\tcc.exe
#
# 任何 C11 编译器都行（tcc 只是本仓库验证过的最轻量的一个，0.5 MB、无需安装）。
param(
    [string]$CC = "",
    [switch]$Quiet
)

$ErrorActionPreference = "Stop"
$R = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Ver = (Get-Content (Join-Path $R "VERSION") -Raw).Trim()
$Build = Join-Path $R "build"
New-Item -ItemType Directory -Force -Path $Build | Out-Null

# 1) 找编译器：-CC 优先，否则按 tcc → gcc → clang → cc 顺序探
function Resolve-CC([string]$explicit) {
    if ($explicit) {
        if (Test-Path $explicit) { return $explicit }
        $c = Get-Command $explicit -ErrorAction SilentlyContinue
        if ($c) { return $c.Source }
        throw "找不到编译器: $explicit"
    }
    foreach ($n in @("tcc", "gcc", "clang", "cc")) {
        $c = Get-Command $n -ErrorAction SilentlyContinue
        if ($c) { return $c.Source }
    }
    throw "PATH 里没有 C 编译器。装一个 tcc（0.5 MB）或传 -CC <路径>。"
}
$CC = Resolve-CC $CC

# 2) 版本号注入：不走 -D（引号在 PowerShell/cmd 里层层转义，错法是 "invalid number"，
#    看不出根因），改成生成一行 #define 再 include 整个编译器 —— 引号只出现一次。
$wrapper = Join-Path $Build "_ver.c"
$verSrc = @"
/* 由 scripts/build_win.ps1 生成，勿手改 */
#define LING_VERSION_STR "$Ver"
#include "../src/lingc.c"
"@
# 必须写成**无 BOM** 的 UTF-8：Windows PowerShell 5.1 的 `Set-Content -Encoding UTF8`
# 会写 BOM，而 tcc 0.9.27 把 BOM 当成非法字节，报的是
# `stddef.h:4: error: ';' expected (got "typedef")` —— 看不出根因。
# pack_win.ps1 早先踩过同一个坑，这里用同一套写法。
[IO.File]::WriteAllText($wrapper, $verSrc, (New-Object System.Text.UTF8Encoding($false)))

# 3) 编译
$out = Join-Path $Build "lingc.exe"
& $CC -o $out $wrapper
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $out)) {
    Write-Host "BUILD=FAIL  编译器返回 $LASTEXITCODE"
    exit 1
}

# 4) 真跑一次 --version（不看文件在不在，看它跑不跑得起来）
$v = & $out --version 2>&1
if ($LASTEXITCODE -ne 0) {
    Write-Host "BUILD=FAIL  lingc.exe 编出来了但跑不起来：$v"
    exit 1
}
if (-not $Quiet) {
    Write-Host "BUILD=PASS  $v"
    Write-Host "  lingc: $out"
    Write-Host "  LING_HOME: $R\rt"
    Write-Host ""
    Write-Host "下一步（本机验证链，全部不需要 AArch64 宿主）："
    Write-Host "  pwsh -File scripts/check_win.ps1        # 编译 + 容器校验 + 文档块 + 契约"
}
exit 0
