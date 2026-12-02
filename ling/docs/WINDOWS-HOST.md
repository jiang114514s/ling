# 在 Windows 宿主上干活（交叉编译 + 编译侧门禁）

这篇只讲一件事：**手里只有一台 x86-64 Windows 机器时，这个仓库还能做什么、怎么做**。
它不改变任何目标平台：产物仍然是 AArch64 的 ELF / Mach-O / PE-ARM64。

一句话结论：

```
Windows/x86-64 能「编」，也能「当场跑产物」——
ling.exe 内嵌了一个 AArch64 解释器（src/a64vm.c），`ling x 产物` 直接执行
ELF64 / Mach-O64 / PE-ARM64，退出码就是程序的退出码。
（PE 目标的**退出**这一步还没接：见 §9 的已知缺口。）
```

---

## 0. 在本机跑产物：`ling x`

```powershell
ling run  a.ling                 # 编 + 立刻跑（编译器 lingc + 解释器都在同一个进程里）
ling build a.ling -o a.elf       # 只编
ling x a.elf                     # 跑一个**已经存在的**产物（ELF/Mach-O/PE）
ling x a.elf hello 世界           # 往后都是程序自己的参数（argv[0] = 产物路径）
ling x -t freebsd a.elf          # ELF 的 syscall 号表按目标选；Mach-O/PE 由加载器定
```

为什么要这条命令：自举（`bootstrap/lingc.ling`）要反复运行「别人编出来的 ELF」，
用 Python 版解释器（`tools/a64run.py`）跑 80 KB 代码的程序要十几秒，`ling x` 是毫秒级。

`ling x` 与 `tools/a64run.py`、`build\a64vm.exe` 三者对同一产物**逐字节一致**：
同一份源码用它编出来的产物 sha256 相同（`tools/bootstrap_diff.py --runner` 可交叉验）。

---

## 1. 为什么需要这篇

`tests/run.sh`、`tools/prove_direct.sh`、`tests/lib_check.sh`、`scripts/wrenos-run.sh`
全部的前提是**能执行 AArch64 产物**（宿主编译器直接 `./产物` 看输出/退出码）。
在没有 ARM64 Linux、没有 Android、没有 qemu 的 Windows 机器上，这些门禁一步都跑不了 ——
于是整条验证链在这台机器上是**空的**。

补上的方式是加一层「编译侧门禁」（`scripts/check_win.ps1`），把不依赖执行的那一半钉住。

---

## 2. 构建：`scripts/build_win.ps1`

```powershell
# 用 PATH 里的编译器（tcc / gcc / clang 任一，按顺序探）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build_win.ps1

# 或显式指定（tcc 是最轻的选择：单个 exe + 头文件目录，约 0.5 MB，无需安装）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build_win.ps1 -CC D:\tools\tcc\tcc\tcc.exe
```

产物是 `build\lingc.exe`（PE32+ x86-64）。它会先真跑一次 `--version` 才报 `BUILD=PASS` ——
不看文件在不在，看它跑不跑得起来。

版本号不走 `-D`：`-DLING_VERSION_STR=\"1.7.0\"` 在 PowerShell/cmd 里层层转义，错法是
`invalid number`，看不出根因。改成生成一行 `#define` 再 `#include "../src/lingc.c"`
（`build/_ver.c`，由脚本生成），引号只出现一次。

---

## 3. 编译器源码里那层移植补丁

只加了宿主层，**词法/语法/类型/代码生成/四个容器写出器一行没动**。
全部集中在 `src/lingc.c` 顶部 `#if defined(_WIN32)` 与两处调用点，
用一个能力宏 `LING_HOST_SELFEXEC`（POSIX=1，Windows=0）统一开关。

| 位置 | 问题 | 处理 |
|---|---|---|
| 头文件 | `<unistd.h> <sys/wait.h> <sys/mman.h>` 不存在 | Windows 换 `<io.h> <direct.h> <process.h>`；`<sys/stat.h> <fcntl.h>` 保留 |
| `fileopen` | `fopen()` 按 **ANSI 代码页**解释文件名，而 `rt/common/手机.ling`、`上手/01-你好.ling` 是 UTF-8 名 | 改成 `MultiByteToWideChar(CP_UTF8)` + `_wfopen`；全仓库的 `fopen` 调用点一个都没改（宏接管） |
| `main` 入口 | 命令行参数是本地代码页（中文系统=GBK）字节，而编译器内部一律 UTF-8 | `win_argv_to_utf8()`：`CP_ACP → CP_UTF8` 就地翻；再把控制台设成 UTF-8（否则诊断满屏乱码） |
| `strtok_r` | msvcrt 没有 | 自带 `ling_strtok_r()`（就地切分、可重入，语义同 POSIX） |
| `strtoull` | msvcrt 只导出 `_strtoui64` | 宏转发 |
| `chmod(path, 0755)` | NTFS 没有 POSIX 执行位 | 退化成空操作（产物拷到目标机时由目标机决定权限） |
| 路径分隔符 | 源码内部一律按 `/` 拼路径、`strrchr(...,'/')` 找目录 | `argv[0]`、源文件路径、`-I` 路径、`LINGPATH` 在入口统一把 `\` 归一成 `/`；`LINGPATH` 分隔符在 Windows 上改 `;`；`HOME` 回落 `USERPROFILE` |
| `--exec`（进程内装载器） | 依赖 `mmap/mprotect` + 内联汇编改 `sp` 跳入口，且要跳的是 AArch64 代码 | 整块 `#if LING_HOST_SELFEXEC`；Windows 上打印「这个宿主不支持进程内执行」返回 127 |
| `--run` | 依赖 `fork/exec/waitpid` | 同样关掉；Windows 上明确报「只能交叉编译」 |

`--target=windows` 那条路本来就完整（PE/COFF ARM64 + kernel32 导入表 + IAT 跳板），
不需要动 —— 它产的是 **ARM64 PE**，给 WoA 用的，跟宿主是不是 x86 无关。

---

## 4. 验证：`scripts/check_win.ps1`

```powershell
$env:LING_PY = "C:\path\to\python.exe"      # 本机 python 若只是商店占位符，必须显式指
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\check_win.ps1
```

五道关，全部不需要 AArch64 宿主：

| # | 查什么 | 用什么 |
|---|---|---|
| ① | 每个「程序」`.ling`（有 `main`）都能编出 5 个目标的容器 | `lingc -t wrenos/linux/freebsd/darwin/windows` |
| ② | 每个产物都按各自容器规范解析通过 | `tools/bin_check.py`（自带解析器，不借 readelf） |
| ③ | 每个运行时库模块都能**单独**被编进一个程序 | 生成 `> 模块` + `= main()` 的 stub 再编 |
| ④ | 文档里的每个翎代码块都能编过 | `tools/doc_check.py` |
| ⑤ | 后端契约 21 条在 5 个平台都齐全 | `tools/api_check.py` |

实测（2026-12，Windows 11 x86-64 + tcc 0.9.27 构建的 lingc.exe）：

```
① 程序 34 个 x 5 目标           OK=170  FAIL=0
② 容器结构校验 170 个产物        OK=170  FAIL=0
③ 运行时库模块逐一编进程序        OK=28 / 28
④ Mach-O 代码签名结构 34 个产物   OK=34   FAIL=0
⑤ 文档代码块门禁                DOC: 共 37 个代码块，0 个编不过  DOC=PASS
⑥ 后端契约                      OK darwin/freebsd/linux/windows/wrenos: 21 个接口全对齐
⑦ 诊断与代码生成探针            PROBE=PASS  11 条（诊断 6 + 差分 4 + 对照 1）
⑧ 文档数字核对                  DOCFACTS=PASS 7 项（内建/模块/函数/编码器/行数）
⑨ 已知答案语料（真执行）         CORPUS: OK=19 FAIL=0（tests/*.ling 逐字比对 expect）

CHECK=PASS
```

③ 是这次新加的：以前没人查「某个库模块能不能被编进程序」，漏掉整模块也发现不了。
第一次跑就抓到两件事 —— 中文模块名在 Windows 上打不开（`fopen` 的代码页问题，见上表），
以及契约里缺 `read_stdin(2)`（见 §5）。

④ 也是新的，而且它一上来就把 darwin 目标打红了：`write_macho()` 那套 ad-hoc 签名
布局几乎全错（SuperBlob magic/count、CodeDirectory 字段宽度、hashSize/hashType、
页哈希与 CDHash 根本没落盘、pc 写进 sp）。按 `cs_blobs.h` 重写之后 34/34 通过，
详见 §5 与 CHANGELOG。这条门禁的价值就在这儿：**没有独立重算，签名"看着有"其实验不过**。

---

## 5. 顺带修掉的真问题

| 问题 | 证据 | 处理 |
|---|---|---|
| `rt/INTERFACE.txt` 缺 `read_stdin(2)` | 五个后端全都实现了（`rt/*/sys.ling`），`io.read_line`/`io.ask`/`gui.input` 全靠它，但契约里没有 → `api_check.py` 永远查不到，新后端照契约写必缺，缺了还全绿 | 补进契约；现在 21 条，5 平台全绿 |
| `docs/ABI.md` 写 Linux `read=0` | `read=0` 在 aarch64 上是 `io_setup`；真值是 63（`rt/linux/sys.ling:12`）—— 这条正是 CHANGELOG 记过已修的老 bug，被写回了「规范」 | 改成 63，并注明以源码为准 |
| `docs/GUIDE.md` 推荐 `--heap=8M` | `atol("8M")` = 8 → 堆被设成 8 字节 | 改成 `--heap=8388608`，并写明只收字节数 |
| `README.md` 说内建只有 16 个 | `BUILTIN_MAP`（`src/lingc.c:2183-2193`）是 21 个 | 改成 21 个并列出，注明单一真源 |
| `库API手册.md` 停在 25 模块 / 306 函数 | 实际 28 / 359（差 `errno` 4 + `glob` 10 + `tty` 36 + `mem` 3），且 `手机` 无描述 | 重新生成（28/359），`gen_api_doc.py` 的 `DESC` 补 `glob`/`errno`/`tty`/`手机` 四项 |
| `上手/README.md` 描述了一个不存在的 IDE 交互 | `ide.py` 的 stdin 是**运行前**填的静态文本框（`ide.py:402-403`），没有「发送」按钮、没有「停止」 | 改成实际行为 |
| `GUIDE.md` 退出码表缺 `106` 除零 | `rt/common/mem.ling` 的 `divz` | 补上 |
| **Mach-O ad-hoc 签名布局全错** | `tools/macho_sign_check.py` 回读 `hello`：22 条 FAIL（SuperBlob magic `0x581d93c4` / count=0、CodeDirectory 字段按 8 字节写、`hashSize=64`、页哈希与 CDHash 一个字节都没落盘、pc 写进 sp） | 按 `cs_blobs.h` 重写 + 补 `__LINKEDIT` 段 + 修 SHA-256 的补长与输出字节序；34 个 darwin 产物全部通过 |
| **PE 特性位把 .exe 标成 DLL** | `Characteristics=0x2022`，`0x2000`=`IMAGE_FILE_DLL`（源码注释自己写着 `TSWASH?`） | 改 `0x0022`，重新解析确认 DLL 位消失 |
| `bin_check.py` 把错误当标准 | `count != 34`、`entry @ +31*8` —— 和 `lingc.c` 里同一个错互为印证 | 一起改成 68 / +32*8，否则新产物会被自家门禁拦下 |

---

## 6. 执行侧：从「一步都跑不了」到「能跑」

一开始这台机器**执行不了任何 AArch64 产物** —— `tests/run.sh` 的逐字比对、`diag.sh` 的
诊断文本、`lib_check.sh` 的库功能、`bootstrap/run.sh` 的双编译器对比，全都卡在
「必须真跑一次产物」这一步上。

现在补上了，用的是 `tools/a64run.py`：一个**只认 lingc 代码生成形状**的迷你 AArch64
解释器。它不是通用模拟器，遇到不认识的编码立刻停下报
`unsupported instruction 0x… @ 0x…`，绝不猜 —— 所以覆盖率是显式的，不会静默算错。

配套两个工具：

| 工具 | 作用 | 实测 |
|---|---|---|
| `tools/a64check.py --corpus` | 19 个 `tests/*.ling`：编→跑→与 `.expect.txt` **逐字比**（含吃 stdin 的 `input`/`gui_input`/`input_event`） | **OK=19 FAIL=0** |
| `tools/a64check.py --bootstrap <用例>` | 宿主 vs 自举编译器，两边产物都进解释器比退出码 | **26/26 通过** |
| `tools/extract_cases.py` | 把 `bootstrap/run.sh` 里内联的 26 条用例抽成 `.ling` 文件 | 26 条 |

`lit42` 还做到了**指令级**：自举产物 text 段 17 条指令（68 字节）与手算 oracle 逐字节一致
（`0x94000003` … `0xD65F03C0`）。也就是说，这台 x86-64 Windows 机器现在能回答
「自举编译器编出来的东西对不对」这个问题，而不用 ARM 硬件、也不用 qemu。

**仍然验不了**（别自欺）：

- **真机系统调用语义**：解释器只实现 `read/write/openat/close/exit/getpid/clock_gettime/
  nanosleep` 这几个，且时钟是假的（`sleep` 直接推进虚拟时钟）。真内核上的信号、权限、
  `fork`、mmap 都不在覆盖范围。
- **编码器与 GNU as 的逐位对照**（`tools/enc_check.py`）：要 `aarch64-none-elf-as` + `objdump`。
  `tools/enc_check_host.py` 是宿主编译器当裁判的静态版，但宿主必须是 AArch64，否则它
  **全部 SKIP 却 exit 0**（假绿，别被它骗）。
- **Mach-O 签名在真机上能不能加载**：要 Apple Silicon。结构合规 ≠ 内核接受。
- **WrenOS（QEMU，EL0）真跑**：`scripts/wrenos-run.sh` 要 `qemu-system-aarch64` + Limine。

要补齐这些，只有两条路：ARM64 Linux/Android 机器，或 WSL2 + `qemu-user-static`
（`binfmt_misc` 让 `execve` 透明转 qemu-aarch64-static）。后者在 Windows 上最省事。
