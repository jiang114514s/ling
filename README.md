# 翎 (Ling)

一门自研编程语言与它的完整工具链。

> **编译链路里没有第二种语言**：`.ling 源码 → AArch64 机器码 → 可执行容器`，
> 不经 C、不经汇编器、不经链接器。词法、语法、类型系统、AArch64 指令编码、
> ELF64 / Mach-O64 / PE-COFF 写出器，以及除「裸系统调用」那几十行胶水以外的
> 全部运行时库，都是这个仓库里的代码写的。
>
> **编译器本身还是用 C 写的**（`ling/src/lingc.c`，单文件）。把编译器也换成翎
> 是正在做的事，见 `ling/bootstrap/`：自举编译器已经能编出一个算术子集，
> 和宿主编译器对同一批用例结果一致，但**还编不了自己**。

---

## 目录

```
ling/            完整源码（v1.7.0）
  src/lingc.c      编译器单文件：词法 / 语法 / 类型 / 代码生成 / 指令编码 / 容器写出
  rt/common/*.ling 运行时库，28 个模块 359 个函数，全是翎写的
  rt/<系统>/sys.ling 唯一的系统依赖：每个系统几十行裸系统调用胶水
  bootstrap/       自举：用翎写的编译器（进度与路线图在里面）
  docs/            GUIDE（上手）· TUTORIAL（17 课）· SPEC（规范）· ABI（适配）
                   PIPELINE（从源码到机器码，含自证方法）· ROADMAP（还没做什么）
                   WINDOWS-HOST（在 Windows 上怎么干活）
  examples/        示例（tour.ling / tour_cn.ling / tour_lead.ling 是同一程序三种形式）
  tests/           逐字比对、边界探针、诊断路径
  tools/           编码对照、容器校验、文档门禁、以及一个迷你 AArch64 解释器
releases/        发布说明与校验和
上手/             17 个中文示例 + 语法速查（从这里开始看最快）
我的程序/         随手写的小程序
库API手册.md      标准库 API 全表（由工具从源码生成）
IDE/ide.py        一个网页版迷你 IDE（http.server + 内嵌 HTML）
```

## 仓库与下载

| 在哪 | 地址 |
|---|---|
| GitHub（主） | <https://github.com/jiang114514s/ling> |
| GitCode（镜像） | <https://gitcode.com/jiang114/ling> |
| Windows 免装包 | <https://github.com/jiang114514s/ling/releases/download/v1.7.0/ling-1.7.0-win64.zip> |

免装包解压即用，里面是 `ling.exe`（自带 AArch64 解释器，x86-64 Windows 上直接跑
`.ling` 产物）、`lingc.exe`（编译器）、`rt/`、`tests/`、`上手/` 和文档；
sha256 = `704fc6e10ffc8cbba7e31fff315431662b752bcf81c63b96d833cd28493548a8`（279033 字节）。
和 Python 的用法一样：写好 `x.ling`，`ling run x.ling` 就跑，`ling build x.ling` 出可执行文件。

## 支持的目标

| `-t` | 容器 | 系统调用约定 | 验证程度 |
|---|---|---|---|
| `wrenos` | ELF64 | `svc #imm`（imm 即调用号） | ✅ QEMU + 自研 WrenOS 内核真跑过 |
| `linux` / `android` | ELF64 | `svc #0`，x8 = 号 | ✅ 真机跑过（Android 13 / aarch64 Linux） |
| `freebsd` | ELF64 | 同 Linux 形状，号表不同 | 🟡 容器结构校验过 |
| `darwin` | Mach-O 64 | `svc #0x80`，x16 = 号 | 🟡 结构 + 签名结构校验过，**真机未验** |
| `windows` | PE/COFF ARM64 | 导入表（kernel32） | 🟡 容器结构校验过，**真机未验** |

「验证程度」是刻意写出来的：**跑过的才说跑过**。

## 快速开始（需要 aarch64 Linux/Android，或自己交叉编译）

```sh
cd ling
sh scripts/build.sh                 # 编 lingc
export LING_HOME=$PWD/rt

./bin/ling run examples/hello.ling           # 编译并运行
./bin/ling test                              # 全量回归
lingc -t darwin -o hello.macho examples/hello.ling   # 编给 macOS/ARM
```

在 x86-64 Windows 上也能编**也能跑**：`ling.exe` 内嵌了一个 AArch64 解释器
（`src/a64vm.c`），同一份产物不用 ARM 机器就能执行，和 Linux/Android 上逐字一致。

```powershell
cd ling
powershell -File scripts\build_win.ps1      # 用 tcc/gcc/clang 任一个编出 lingc.exe
powershell -File scripts\check_win.ps1      # 10 道编译侧/执行侧门禁
powershell -File scripts\pack_win.ps1       # 打出 dist\ling-<版本>-win64\ 和 zip
```

执行侧另有一份 Python 版解释器 `tools/a64run.py`（只认 lingc 代码生成形状）+
`tools/a64check.py`，用于交叉验证 C 解释器的行为。

## 语言速览（引线形式）

每个逻辑行以一个标点开头，块靠缩进：

```ling
> io

= fib(n int) int
  ? n < 2
    ^ n
  ^ fib(n - 1) + fib(n - 2)

= main() int
  * k in 0..10
    ! io.println(fib(k))
  ^ 0
```

十二个标记：`>` 引入 · `:` 类型 · `=` 函数 · `@` 声明 · `$` 赋值 · `!` 调用 ·
`^` 返回 · `?` 条件 · `\` 否则 · `~` 循环/跳出 · `*` 遍历 · `#` 注释。
中文正式形式与 ASCII 形式共用同一套 token，逐词可互换。

## 文档入口

- 想立刻跑起来：`上手/README.md`
- 完整语法与语义：`ling/docs/SPEC.md`
- 17 课教程：`ling/docs/TUTORIAL.md`
- 常用配方（读文件/JSON/排序/界面/发版）：`ling/docs/GUIDE.md`
- 还没做什么、为什么：`ling/docs/ROADMAP.md`
- 这台机器上能验什么、不能验什么：`ling/docs/WINDOWS-HOST.md`

## 状态（别信口号，看门禁）

当前实现的门禁都在 `ling/scripts/` 与 `ling/tests/`：机器码编码与 GNU as 逐条对照、
容器结构按各平台规范回读、文档里的代码块逐个编译、文档里的数字与源码核对、
Mach-O 签名用 hashlib 独立重算、自举编译器与宿主编译器的差分。

**已知没做到**的（`ling/docs/ROADMAP.md` 有完整清单）：只有 AArch64 一个后端；
没有泛型容器、枚举、模式匹配、异常传播、DWARF 调试信息；自举还没到不动点。
