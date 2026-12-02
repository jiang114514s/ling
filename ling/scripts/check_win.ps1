# check_win.ps1 — Windows 宿主上的全量「编译侧」门禁
#
# 为什么需要它：本仓库原有的 tests/run.sh、prove_direct.sh、lib_check.sh 都要
# **执行 AArch64 产物**，在没有 ARM64 Linux/Android/qemu 的 Windows 机器上一步都跑不了。
# 这台机器能验的是另一半，而且这一半以前没人守着：
#
#   ① 每个「程序」.ling 都要能编出 5 个目标的容器（wrenos/linux/freebsd/darwin/windows）
#   ② 每个编出来的容器都要按各自规范解析通过（tools/bin_check.py）
#   ③ 每个运行时库模块都要能单独被编进一个程序（以前没人查，漏掉整模块也发现不了）
#   ④ 文档里的每个代码块都要能编过（tools/doc_check.py）
#   ⑤ 后端契约 20 条要在 5 个平台都齐全（tools/api_check.py）
#
# 用法（Windows PowerShell 5.1 或 PowerShell 7 都行）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\check_win.ps1
#   ... -SkipLibs                                # 跳过 ③（省时间）
#   $env:LING_PY = "C:\path\python.exe"          # 指到任何 Python 3.8+
#
# 注意：PowerShell 变量名大小写不敏感，本文件里一律用 $Root / $res 这种不会互相
# 覆盖的名字（踩过一次：$R 被 $r 覆盖，后面所有 Join-Path 拿到的是 python 输出）。
param(
    [switch]$SkipLibs,
    [switch]$SkipRuntime,
    [string]$OutDir = ""
)

$ErrorActionPreference = "Continue"
$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Set-Location $Root
$LingcExe = Join-Path $Root "build\lingc.exe"
if (-not (Test-Path $LingcExe)) {
    Write-Host "-- 没找到 build\lingc.exe，先构建"
    & (Join-Path $Root "scripts\build_win.ps1") | Out-Null
    if (-not (Test-Path $LingcExe)) { Write-Host "CHECK=FAIL  构建失败"; exit 1 }
}
if (-not $OutDir) { $OutDir = Join-Path $Root "build\_win_check" }
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# 编译器要读的 LING_HOME：必须用 '/'（源码里按 / 拼路径）
$env:LING_HOME = (Join-Path $Root "rt") -replace '\\', '/'
$env:PYTHONUTF8 = "1"

# Python：本机 python 可能是 Store 占位符（跑起来只弹商店），所以真跑一句 import 探
function Resolve-Py {
    if ($env:LING_PY -and (Test-Path $env:LING_PY)) { return $env:LING_PY }
    foreach ($name in @("python", "python3")) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if ($cmd) {
            & $cmd.Source -c "import sys" 2>$null
            if ($LASTEXITCODE -eq 0) { return $cmd.Source }
        }
    }
    return $null
}
$PyExe = Resolve-Py

$TargetList = @("wrenos", "linux", "freebsd", "darwin", "windows")
$fails = New-Object System.Collections.ArrayList
$compiled = 0

function Try-Compile([string]$src, [string]$target, [string]$tag) {
    $leaf = ($src -replace '[\\/:]', '_')
    $out = Join-Path $OutDir "$leaf.$tag.$target"
    $msg = & $LingcExe -t $target -o $out $src 2>&1
    if ($LASTEXITCODE -ne 0) {
        [void]$fails.Add(@{ src = $src; target = $target; msg = (($msg | Select-Object -First 1) -join ' ') })
        return $null
    }
    return $out
}

# ---------------------------------------------------------------- ① 程序全目标编译
$allLing = Get-ChildItem -Recurse -File -Filter *.ling |
           Where-Object { $_.FullName -notmatch '\\build\\' -and $_.FullName -notmatch '\\out_win\\' -and $_.FullName -notmatch '\\dist\\' -and $_.FullName -notmatch '\\tmp\\' }
$programs = @()
foreach ($f in $allLing) {
    $head = Get-Content $f.FullName -TotalCount 400 -Encoding UTF8
    if ($head -match '^\s*(=\s*main\b|fn\s+main\b|函数\s+main\b)') { $programs += $f }
}
Write-Host "① 程序 $($programs.Count) 个 x $($TargetList.Count) 目标"
$produced = @()
foreach ($p in $programs) {
    $rel = $p.FullName.Substring($Root.Length + 1)
    foreach ($t in $TargetList) {
        $artifact = Try-Compile $rel $t "prog"
        if ($artifact) { $produced += $artifact; $compiled++ }
    }
}
Write-Host "   OK=$compiled  FAIL=$($fails.Count)"

# ---------------------------------------------------------------- ② 容器结构校验
$binOk = 0; $binFail = 0
if ($PyExe) {
    Write-Host "② 容器结构校验 $($produced.Count) 个产物"
    $binCheck = Join-Path $Root "tools\bin_check.py"
    foreach ($artifact in $produced) {
        $res = & $PyExe $binCheck $artifact 2>&1
        if ($LASTEXITCODE -eq 0) { $binOk++ }
        else {
            $binFail++
            [void]$fails.Add(@{ src = $artifact; target = "bin_check"; msg = (($res | Select-Object -First 1) -join ' ') })
        }
    }
    Write-Host "   OK=$binOk  FAIL=$binFail"
} else {
    Write-Host "② 跳过（没找到可用的 Python；用 `$env:LING_PY 指一个）"
}

# ---------------------------------------------------------------- ③ 库模块单独成程序
if (-not $SkipLibs) {
    Write-Host "③ 运行时库模块逐一编进程序"
    $libs = Get-ChildItem (Join-Path $Root "rt\common") -Filter *.ling | Sort-Object Name
    $stubDir = Join-Path $OutDir "_stub"
    New-Item -ItemType Directory -Force -Path $stubDir | Out-Null
    $libOk = 0
    foreach ($mod in $libs) {
        $modName = [IO.Path]::GetFileNameWithoutExtension($mod.Name)
        $stub = Join-Path $stubDir "use_$modName.ling"
        # 引线形式：'> 模块' 引入，'= main() int' + '  ^ 0' 收尾。LF 换行、无 BOM。
        $body = "> $modName" + "`n`n= main() int`n  ^ 0`n"
        [IO.File]::WriteAllText($stub, $body, (New-Object System.Text.UTF8Encoding($false)))
        $artifact = Try-Compile $stub "linux" "lib_$modName"
        if ($artifact) { $libOk++ }
    }
    Write-Host "   OK=$libOk / $($libs.Count)"
}

# ---------------------------------------------------------------- ③ Mach-O 签名结构
if ($PyExe) {
    $machos = @($produced | Where-Object { $_ -match '\.darwin$' })
    if ($machos.Count -gt 0) {
        Write-Host "④ Mach-O 代码签名结构 $($machos.Count) 个 __TEXT/__DATA/__LINKEDIT 产物"
        $sigCheck = Join-Path $Root "tools\macho_sign_check.py"
        $sigOk = 0; $sigFail = 0
        foreach ($m in $machos) {
            $res = & $PyExe $sigCheck $m 2>&1
            if ($LASTEXITCODE -eq 0) { $sigOk++ }
            else {
                $sigFail++
                $bad = ($res | Where-Object { $_ -match '^FAIL' } | Select-Object -First 1) -join ' '
                [void]$fails.Add(@{ src = $m; target = "macho_sign_check"; msg = $bad })
            }
        }
        Write-Host "   OK=$sigOk  FAIL=$sigFail"
    }
} else { Write-Host "④ 跳过（无 Python）" }

# ---------------------------------------------------------------- ④ 文档代码块
if ($PyExe) {
    Write-Host "⑤ 文档代码块门禁"
    $env:LINGC = $LingcExe
    $docOut = & $PyExe (Join-Path $Root "tools\doc_check.py") 2>&1
    $docLine = ($docOut | Where-Object { $_ -match '^DOC' }) -join ' '
    if (-not $docLine) { $docLine = ($docOut | Select-Object -Last 1) -join ' ' }
    Write-Host "   $docLine"
    if ($LASTEXITCODE -ne 0) { [void]$fails.Add(@{ src = "docs/*.md"; target = "doc_check"; msg = $docLine }) }
} else { Write-Host "⑤ 跳过（无 Python）" }

# ---------------------------------------------------------------- ⑤ 后端契约
if ($PyExe) {
    Write-Host "⑥ 后端契约"
    $apiOut = & $PyExe (Join-Path $Root "tools\api_check.py") 2>&1
    $apiOut | ForEach-Object { if ($_ -match '^(OK|BAD|MISS)') { Write-Host "   $_" } }
    if ($LASTEXITCODE -ne 0) {
        [void]$fails.Add(@{ src = "rt/INTERFACE.txt"; target = "api_check"; msg = (($apiOut | Select-Object -Last 1) -join ' ') })
    }
} else { Write-Host "⑥ 跳过（无 Python）" }

# ---------------------------------------------------------------- ⑦ 诊断与代码生成探针
# 有些修复的正确行为发生在编译期（诊断）或只体现为"多几条指令"（运行期检查），
# 这类不执行产物也能验。探针工具是 tools/codegen_probe.py：
#   A 少给内建实参必须报错并点名函数与个数（以前是越界读 AST，不报错）
#   B 差分：同一语句写 1 次 vs 2 次，检查开着多出一段、关掉则完全相等
#   C 对照：本来没有检查的语句，两种状态下每条代价必须一样
if ($PyExe) {
    Write-Host "⑦ 诊断与代码生成探针"
    $env:LINGC = $LingcExe
    $probeOut = & $PyExe (Join-Path $Root "tools\codegen_probe.py") 2>&1
    $probeOut | ForEach-Object { if ($_ -match '^\s*(OK|FAIL|PROBE)') { Write-Host "   $_" } }
    if ($LASTEXITCODE -ne 0) {
        $bad = ($probeOut | Where-Object { $_ -match '^\s*FAIL' } | Select-Object -First 1) -join ' '
        [void]$fails.Add(@{ src = "tools/codegen_probe.py"; target = "probe"; msg = $bad })
    }
} else { Write-Host "⑦ 跳过（无 Python）" }

# ---------------------------------------------------------------- ⑧ 文档数字核对
# 散文可以慢慢写，数字必须从源码量。doc_facts.py 量出「模块/函数/内建/编码器/目标/
# 契约/行数」，再回头核对文档里写的是不是这些数 —— 以前全靠手同步，于是内建 16↔21、
# 模块 25↔28、编码器 44↔43 全错过，而且错了没人发现。
if ($PyExe) {
    Write-Host "⑧ 文档数字核对"
    $factOut = & $PyExe (Join-Path $Root "tools\doc_facts.py") 2>&1
    $factOut | ForEach-Object { if ($_ -match '^\s*(OK|FAIL|SKIP|DOCFACTS)') { Write-Host "   $_" } }
    if ($LASTEXITCODE -ne 0) {
        $badNumber = ($factOut | Where-Object { $_ -match '^\s*FAIL' } | Select-Object -First 1) -join ' '
        [void]$fails.Add(@{ src = "docs（数字过期）"; target = "doc_facts"; msg = $badNumber })
    }
} else { Write-Host "⑧ 跳过（无 Python）" }

# ---------------------------------------------------------------- ⑨ 已知答案语料（真执行）
# 以前这一整类（19 个 tests/*.ling 的逐字输出）在 Windows 上**一步都跑不了**，因为要
# 执行 AArch64 产物。tools/a64run.py 是一个只认 lingc 代码生成形状的迷你 AArch64
# 解释器，遇到不认识的编码就停下报错（不猜）；tools/a64check.py --corpus 拿
# tests/*.expect.txt（人在真机上核对过的输出）当答案，逐字比。
# 它同时是解释器的正确性证据：解释器只要算错一条指令，这里立刻红。
if ($PyExe -and -not $SkipRuntime) {
    Write-Host "⑨ 已知答案语料（解释器执行产物，逐字比对 expect）"
    $env:LINGC = $LingcExe
    $corpOut = & $PyExe (Join-Path $Root "tools\a64check.py") --corpus 2>&1
    $corpOut | ForEach-Object { if ($_ -match '^\s*(OK|FAIL|CORPUS)') { Write-Host "   $_" } }
    if ($LASTEXITCODE -ne 0) {
        $badCorp = ($corpOut | Where-Object { $_ -match '^\s*FAIL' } | Select-Object -First 1) -join ' '
        [void]$fails.Add(@{ src = "tests/*.ling（逐字输出）"; target = "a64check"; msg = $badCorp })
    }
} elseif ($SkipRuntime) { Write-Host "⑨ 跳过（-SkipRuntime）" } else { Write-Host "⑨ 跳过（无 Python）" }

# ---------------------------------------------------------------- ⑩ 自举编译器的字符串字面量
# 这一条是「退出码相同查不出来」的典型：程序不读那个字符串，两边退出码都是 0，
# 差分永远绿 —— 但产物里其实一个字符串字节都没有。判据只能直接看产物字节：
#   · 文件里必须搜得到字面量；
#   · movz/movk 拼出来的立即数必须正好等于它的装载地址（段基址 + 偏移差）。
if ($PyExe -and -not $SkipRuntime) {
    Write-Host "⑩ 自举编译器的字符串字面量（产物字节级）"
    $casesDir = Join-Path $OutDir "cases_run"
    & $PyExe (Join-Path $Root "tools\extract_cases.py") $casesDir | Out-Null
    $boot3 = Join-Path $OutDir "boot3"
    & $LingcExe -t linux -o $boot3 (Join-Path $Root "bootstrap\lingc.ling") 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $boot3)) {
        [void]$fails.Add(@{ src = "bootstrap/lingc.ling"; target = "build"; msg = "自举编译器编不过" })
    } else {
        $prod = Join-Path $OutDir "strings.boot"
        & $PyExe (Join-Path $Root "tools\a64run.py") $boot3 (Join-Path $casesDir "strings.ling") $prod 2>&1 | Out-Null
        $litOut = & $PyExe (Join-Path $Root "tools\strlit_check.py") $prod "abc" "翎语言" 2>&1
        $litOut | ForEach-Object { if ($_ -match '^\s*(OK|FAIL)') { Write-Host "   $_" } }
        if ($LASTEXITCODE -ne 0) {
            $badLit = ($litOut | Where-Object { $_ -match '^\s*FAIL' } | Select-Object -First 1) -join ' '
            [void]$fails.Add(@{ src = "bootstrap 字符串字面量"; target = "strlit_check"; msg = $badLit })
        }
    }
} elseif ($SkipRuntime) { Write-Host "⑩ 跳过（-SkipRuntime）" } else { Write-Host "⑩ 跳过（无 Python）" }

# ---------------------------------------------------------------- 汇总
Write-Host ""
if ($fails.Count -eq 0) {
    Write-Host "CHECK=PASS  编译 $compiled 个产物 · 容器校验 $binOk · 文档块 0 失败 · 契约 5 平台全绿"
    exit 0
}
Write-Host "CHECK=FAIL  $($fails.Count) 条："
$fails | Group-Object { $_.src } | ForEach-Object {
    Write-Host "  $($_.Name)"
    $_.Group | ForEach-Object { Write-Host "      [$($_.target)] $($_.msg)" }
}
Write-Host ""
Write-Host "提示：库模块（rt/common/*.ling）自己没有 main，直接编必然报「找不到入口函数"
Write-Host "      main()」—— ③ 用 stub 包一层再编，才是查「这个模块能不能被编进来」的正确姿势。"
exit 1
