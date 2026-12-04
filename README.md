# 翎 (Ling) — 一门自己长出机器码的语言

> 不是 DSL，不是字节码，不借别人的汇编器。
> 词法、语法、类型系统、AArch64 指令编码、ELF / Mach-O / PE 写出器、
> 以及除系统调用层以外的全部运行时库 —— 都是这个仓库里的代码写的。
> 运行时库（内存分配器、字符串、列表、排序、IO）本身也是用翎写的。
>
> **编译链路里没有第二种语言**：`.ling → AArch64 机器码 → 可执行文件`，
> 不经 C、不经汇编器、不经链接器。自己验一遍：`sh tools/prove_direct.sh`
> （把 lingc 单独丢进空目录，清空 PATH，它照样编出能跑的机器码）。
> 细节与证据见 [docs/PIPELINE.md](docs/PIPELINE.md)。
>
> **正在自举**：用翎自己重写编译器（`bootstrap/`）。现在已经能用翎拼出
> AArch64 指令与 ELF、编译一个算术子集；目标是让它编译自己。进度与路线图见
> [bootstrap/README.md](bootstrap/README.md)。

## 下载（免装包）

Windows x64 直接下 zip 解压就用，里面 `bin/ling.exe` 自带 AArch64 解释器，
写一个 `x.ling` 然后 `ling run x.ling` —— 和 Python 的用法一样：

- `https://github.com/jiang114514s/ling/releases/download/v1.7.0/ling-1.7.0-win64.zip`
  （sha256 `704fc6e10ffc8cbba7e31fff315431662b752bcf81c63b96d833cd28493548a8`，279033 字节）

源码仓库：GitHub <https://github.com/jiang114514s/ling> ·
GitCode <https://gitcode.com/jiang114/ling>（同一棵树，两个镜像）。

## 它跑在哪些系统上

| `--target=` | 容器 | 系统调用约定 | 验证程度 |
|---|---|---|---|
| `wrenos`  | ELF64（段紧排） | `svc #imm16`，imm 即调用号，参数 x0..x2 | ✅ **真跑过**：QEMU virt + 自研 WrenOS 内核，EL0 用户态 |
| `android` | ELF64 | `svc #0`，x8 = 号，参数 x0..x5 | ✅ **真跑过**：本机 Android 13 内核 aarch64 |
| `linux`   | ELF64 | 同上 | ✅ **真跑过** |
| `freebsd` | ELF64 | 同 Linux 形状，号表不同 | 🟡 容器结构校验通过，未在真机跑 |
| `darwin`  | **Mach-O 64**（`__text/__rodata/__data/__bss` + `LC_UNIXTHREAD`） | `svc #0x80`，x16 = 号，进位=出错 | 🟡 容器结构校验通过（真机加载还差 ad-hoc 签名） |
| `windows` | **PE/COFF ARM64**（.text/.rdata/.data + kernel32 导入表） | 不走裸 syscall，走导入表跳板 | 🟡 容器结构校验通过 |

「验证程度」这一列是刻意写出来的：**跑过的才说跑过**。
`tests/run.sh` 会把 6 个目标全编一遍并用 `tools/bin_check.py` 按规范解析校验产物结构。

## 第一次上手看这份

**[docs/GUIDE.md](docs/GUIDE.md)** —— 怎么装、常用配方（读文件/词频/排序/JSON/日志/测试）、
包管理、出软件版本、出错对照表。下面这段是给已经装了的人看的。

## 先跑起来

外部文件夹里有一份「上手」目录，17 个示例按顺序看就行：

```sh
cd <你把 zip 解压到的地方>/上手
ling run 01-你好.ling
```

第一次用的话，从 [上手/README.md](../上手/README.md) 开始（语法速查 + 六个示例 + 编给别的系统）。

## 五分钟上手

```sh
sh scripts/build.sh                # 编译编译器 + 机器码编码对照（46 条 vs GNU as）
export LING_HOME=$PWD/rt

./bin/ling run examples/hello.ling                       # 本机（Android/Linux）直接跑
lingc -t wrenos  -o hello.wren.o examples/hello.ling     # 给 WrenOS 编
lingc -t darwin  -o hello.mac   examples/hello.ling      # 给 macOS/ARM 编
lingc --targets                                          # 列出所有目标
./bin/ling wren  examples/hello.ling                     # 塞进 QEMU 里的 WrenOS 真跑
./bin/ling cross tests/suite.ling                        # 同一份源码：WrenOS vs Linux 逐字比对
./bin/ling test                                          # 全量回归
```

WrenOS 那一侧需要本机有 `qemu-system-aarch64`、`aarch64-none-elf-*` 和
Limine（`/tmp/limine-binary`）；`scripts/wrenos-run.sh` 会自己复制一份 WrenOS
源码树到 `.harness/`，注入开机程序表、构建 ISO、抓串口，**不会碰你的主源码树**。

## 语言速览（引线形式 v1.4 起）

**引线语法**是翎从 v1.4 起的另一种写法：每个逻辑行以**一个标点**开头，那个标点
决定这行是什么。用的全是任何键盘都能直接敲出来的字符，**没有任何生僻符号**：

| 标记 | 含义 | 例子 |
|---|---|---|
| `>` | 引入模块 | `> io` |
| `:` | 定义类型 | `: Point` |
| `=` | 定义函数 | `= add(a int, b int) int` |
| `@` | 声明变量 | `@ n int = 0` |
| `$` | 赋值 | `$ n = n + 1` |
| `!` | 调用 | `! io.println(n)` |
| `^` | 返回 | `^ n` |
| `?` | 条件 | `? n > 0` |
| `\` | 否则（可带条件，即"否则若"） | `\ n == 0` |
| `~` | 循环 / 跳出 / 继续 | `~ i < 10` · `~ (跳出)` |
| `*` | 遍历 | `* k in 0..8` |
| `#` | 注释 | `# 到行尾` |

块就是**缩进**，不需要花括号；标记只在**行首**有专义，行中的 `* ~ ? : =` 还是
原来的运算符 —— 所以老代码一个字都不用改。

```ling
> io

: Point
  x int
  y int

= fib(n int) int
  ? n < 2
    ^ n
  ^ fib(n - 1) + fib(n - 2)

= main() int
  @ p Point
  $ p.x = 7
  $ p.y = 11
  ! io.println(p.x + p.y)

  @ i int = 0
  ~ i < 100
    $ i = i + 1
    ? i == 4
      ~ (跳出)

  * k in 0..8
    ! io.println(fib(k))

  ^ 0
```

**一门语言，两种形式，同一套底层**：中文形式、ASCII 形式、引线形式编出来的
可执行文件行为完全一致 —— `tests/lead.ling` 与 `examples/tour_lead.ling`
在 Android/Linux 与自研 WrenOS（QEMU，EL0 用户态）上输出逐字节相同。
编译器还是自研的：直接产出 AArch64 机器码与 ELF/Mach-O/PE 容器，
不经过 C、Python 或任何汇编器/链接器。

## 语言速览（中文形式）

翎的正式代码形式全用中文关键字和中文标点。下面是完整示例：

```ling
引入 "io"
引入 "list"
引入 "sort"

类型 点 = 结构 { x：整数、y：整数 }

函数 斐波（n：整数）→ 整数 {
    如果 n < 2 { 返回 n }
    返回 斐波(n - 1) + 斐波(n - 2)
}

函数 main（）→ 整数 {
    io.println("你好，翎！")              ※ 中文标识符外的字符串随便用
    io.println(斐波(25))

    可变 p：点                            ※ 聚合类型：形参传引用，赋值即整体拷贝
    p 的 x = 3  p 的 y = 4
    io.println(p 的 x * p 的 x + p 的 y * p 的 y)

    可变 s = slice(整数, 8)               ※ 堆上切片：s.len / s.cap / s.data
    循 i 于 0..s.len { s[i] = (i * 37) % 11 }

    可变 l = list.new(4)                  ※ 可变长列表（会自动扩容、回收）
    循 i 于 0..s.len { list.push(l, s[i]) }
    sort.sort(l, sort.cmp_int)            ※ 函数指针当比较器
    io.println(list.len(l))

    可变 trace = ""
    缓行 trace = trace + "再见"            ※ 缓行：登记后进栈，函数退出时倒序执行
    trace = "你好"
    io.println(trace)
    返回 0
}
```

* 类型：`整数`(64 位) `布尔` `字节` `文本` `无`、`*T`、`[N]T`、`[]T`、`结构`。
* 文本按 UTF-8 处理：`.len` 是字节数，要按**字符**数/切/对齐就用 `utf8` 库
  （`utf8.chars` `utf8.char_slice` `utf8.width` `utf8.words` `utf8.pad_width`）。
* 一切值都是单个 64 位字：`文本`/`[]T` 是指向带头结构的指针（`s.len`、`s.data`）。
* 静态强类型，**不做整数→布尔隐式转换**；指针转换要显式 `cast(T, x)`。
* 函数可重载（按参数类型分派），也可以当值传（`*无` 即函数指针）。
* 越界、空指针、断言都有默认检查；越界会调 `mem.oob` 报出「索引 / 长度」再退出。
* 内建函数只有 21 个（`sizeof` `addr_of` `sys_raw` `heap_base` `heap_size` `cast` `alloc`
  `slice` `assert` `trap` `len` `ptr_add` `memcpy` `call_import` `os_kind` `os_name`
  `raw_argc` `raw_argv` `raw_envp` `ling_deps` `ling_version`），其余全是翎自己写的库。
  单一真源是 `src/lingc.c` 的 `BUILTIN_MAP`（grep 一次就知道，别数第二遍）。

**ASCII 兼容形式**（v1.0 写法，完全等价）：与上面中文形式逐对应，关键字改为 `import`/`fn`/`var`/`if`/`else`/`return`/`for`/`in`/`defer` 等，类型改为 `int`/`bool`/`byte`/`str`/`void`，成员访问改为 `.`，返回箭头改为 `->`，标点保持 ASCII（`;` `,` `:` `(` `)` `[` `]`）。详见 `examples/tour.ling` 与 `examples/tour_cn.ling` 对比。

## 目录

```
src/lingc.c        编译器单文件（词法/语法/类型/代码生成/ELF·Mach-O·PE 写出器）
rt/<系统>/sys.ling 每个系统一层的「裸系统调用」后端（差异全在这）
rt/INTERFACE.txt   系统后端契约（api_check.py 校验）
rt/common/*.ling   跨系统运行时（28 个模块）：mem str utf8 io bytes path list map sort rand
                   json time args env fs fmt test dyn event gui ui input_event
                   glob errno tty os math 手机
examples/          示例（tour.ling 是教程的活体示范）
tests/             suite.ling 跨系统逐字比对 · surface.ling 教程 API 全点一遍 · cli.sh 诊断路径
tools/             enc_check.py 编码对照 GNU as · bin_check.py 容器结构校验 · api_check.py 后端契约
                   doc_check.py 把 docs 里的翎代码块逐个编译（文档说谎就红）
                   prove_direct.sh 自证「编译链路里没有第二种语言」
pkgs/textkit/      一个真实的外部包示例（带 pkg.info，ling list 能看见）
bootstrap/         自举：用翎写的编译器（现在能生成机器码并编译一个子集）
scripts/           build.sh、wrenos-run.sh（QEMU 真跑）、cross_check.sh（双系统比对）
docs/              GUIDE.md 上手手册 · TUTORIAL.md 17 课 · SPEC.md 规范 · ABI.md 适配
                   PIPELINE.md 从源码到机器码（含自证方法） · ROADMAP.md 还没做什么
VERSION / CHANGELOG.md   版本号单一来源 + 发布记录
pkgs/textkit/      外部包示例（ling list 能看见）
```

## 放在这台手机上的两个实际限制

* 这个文件夹是**手机共享存储**挂进来的（Settings → Mount External Folders），
  它**不带执行位**：源码、文档、`.ling` 放这儿没问题，但编译出来的 `lingc`
  和产物在这儿跑不起来（`Permission denied`）。所以：
  * `sh scripts/install.sh` 会把 `lingc` / `ling` 装到 `/usr/local/bin`，
    标准库仍指向这里；
  * 各脚本会自己找一个「能执行」的临时构建目录（`/tmp/ling-build` 等），
    判定办法是真跑一次 `--version` 而不是看权限位（`scripts/lingc_path.sh`）。
* 同一个原因，原始开发机上**建不了 git 仓库**（`git init` 会 fatal），带 git 历史的工作副本
  另放在 `/var/minis/workspace/ling-dev/ling`；这份 zip 里没有 `.git`。

## 设计上的几句实话

* **为什么值一律 8 字节？** 因为代码生成器要短、要不出错。聚合类型用「地址即值」
  的规则，形参传引用，结构体赋值才走一次 `memcpy`。这换来的是一致性，不是性能。
* **没有死代码消除？现在有了。** 编译器跑两趟：第一趟静默走完语义与生成流程（不落一个字节），
  顺手把「谁被引用过」记下来；第二趟只给被引用的函数落字节。`hello.ling` 的 text 从
  19992 → 9600 字节，`tour.ling` 55756 → 40164。这是**保守的引用剔除**（被任何函数引用过就留，
  不区分该调用者自己是否可达），`--no-dce` 可以退回全量，两者输出逐字节相同（回归里比着）。
* **为什么不给自己写 libc？** 因为不划算也不诚实。系统调用是内核提供的 ABI，
  每个系统一层的 `rt/<系统>/sys.ling` 就是那 30 行胶水；剩下的分配器、字符串、
  排序都在翎里。WrenOS 的 EL0 连 `mmap` 都没有，所以语言堆从一开始就是
  `.bss` 上的静态区 + 自研分配器，这份约束反而是好事：它逼着同一套代码
  在功能最少的系统上也能跑。
* **机器码怎么保证没编错？** `tools/enc_check.py` 把编码器的每条输出与 GNU as
  逐位对照（46 条），任何一条不一致 `scripts/build.sh` 就红。这不是形式主义：
  `stp` 前变址的 base 我一开始多带了一位，直接把函数序言写成了 `ldp`，
  靠这个对照加一轮 gdb 才抓到。
