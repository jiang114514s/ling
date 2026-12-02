# 翎自举：`rt` 库的语言特性清单与依赖图（RT-NEEDS）

本文件回答一个问题：**要让 `bootstrap/lingc.ling` 编得动 `rt/common/*.ling`，它的前端还差什么、链接要先拉哪些模块。**
所有数字都是数出来的，不是估的；每条声明后面都能追到 `文件:行号`。

测量时间：2026-12-02 20:32–20:41（本地）。只读测量，没有改任何 `.ling`/`.c`/`.sh`。

---

## 0. 计数口径（先看这节，不然数字对不上）

| 项 | 值 | 怎么数的 |
|---|---|---|
| 被测文件 | `rt/common/*.ling` **28 个** + `rt/<os>/sys.ling` **5 个** = 33 个 `.ling` | `Get-ChildItem -Recurse -File rt`，`INTERFACE.txt` 不计 |
| `rt/common` 行数 | **3115 行** | 按 `\n` 切分计数 |
| `rt/common` 函数声明 | **359** | 两种独立数法互验：① 行级正则 `^fn NAME(` → 359；② 28 个文件逐个求和 → 359。与项目里「359 个函数」的说法一致 |
| `rt/common` **唯一**函数名 | **351** | 359 − 8。差值全在 `io.ling`：`print` ×4（11–14 行）、`println` ×5（16–20 行）、`print2` ×2（25–26 行）＝ 3+4+1 个额外声明 |
| 5 个后端函数声明 | 113（darwin 22 / freebsd 22 / linux 22 / windows 23 / wrenos 24） | 同上正则 |
| 注释 | `#` 与 `//` 到行尾都不算代码；**字符串里的 `#`/`//` 不算注释** | 手写扫描器（认 `"` 与 `\"` 转义）。结构计数把字符串内容替换成 `x`，字面量计数保留原文 |
| 「出现次数」定义 | 在 `rt/common` 28 个文件的**代码**（去注释）里命中的次数；同一行出现 2 次算 2 | 同上扫描器，逐行正则 |
| 行号 | 与 `read` 工具 / `Select-String` 一致 | 抽样复核：`linux/sys.ling:27`、`args.ling:5`、`lingc.c:3586`、`lingc.c:5363` |

**一个必须先知道的坑**：`bootstrap/lingc.ling` 在本次测量期间正被另一个 agent 编辑——
20:32 时 1733 行 / 61422 B → 20:35 时 1868 行 → 20:38 时 2174 行 / 71046 B（`b717c5172d7d`）→ 20:41 时 2174 行 / 71074 B（`1a45ff16e79e`）。
**§1.4 与 §3 里所有 lingc.ling 的数字绑定快照 `1a45ff16e79e`（2174 行 / 154 函数 / 48 个 `@` 全局 / 24 对 `模块.函数`）**；
前一个快照 `b717c5172d7d` 的这些数字完全相同，只有行号会随后续编辑漂移。复核请先对 hash；**行号漂了就按引用的代码原文搜**（本文引 lingc.ling 时都带了原文串）。
`rt/**` 全部稳定（mtime 都是 2026-09/10/11，测量期间未变）。

---

## 1. 特性清单

### 1.0 结论先行：rt 是「经典形式」，bootstrap 只会「引线形式」

| 事实 | 证据 |
|---|---|
| `rt/**/*.ling` 33 个文件里，**行首出现引线标记 `@ $ ^ \ ~ * ? ! : > =` 的代码行 = 0 行** | 逐行扫（去注释、去空行） |
| 全部 33 个文件都写 `import "x"`（共 49 行），**没有一行 `> 模块`** | 同一次扫描；`os.ling:1` 的注释里提到 `> os` 只是注释 |
| 全部 33 个文件都是花括号 + 分号可选形式 | 例：`bytes.ling:4`、`io.ling:74` |
| `bootstrap/lingc.ling` 是纯引线形式：`>`×7、`=`×154、`:`×1、`@`×203、`$`×218、`!`×474、`^`×252、`?`×205、`\`×45、`~`×61、`*`×2 | §1.4 |

宿主编译器的方言判据是 `lead_style()`（`lingc.c:1541-1547`）：**任一逻辑行首 token 是 `^ $ \ @` 就当引线形式**。
所以 `rt` 的 33 个文件全部走经典解析器 `parse_file()`（`lingc.c:1881-1966`），而 `bootstrap/lingc.ling` 只有引线解析器。
**这条是自举路上最大的一道墙，见 §5.1。**

### 1.1 声明与类型（`rt/common` 28 文件）

| 构造 | 次数 | 最短真实例子 | 备注 |
|---|---|---|---|
| 顶层全局 `var` / `let` | **43**（`let` 27 + `var` 16） | `bytes.ling:6` `let CHUNK_MIN = 32` | 分布：errno 12、mem 10、json 8、io 5、fs 4、bytes/gui/test/tty 各 1 |
| 顶层 `@` 全局（引线） | **0** | — | rt 里没有；`lingc.ling:26` `@ TEXT_VA int = 4194304`（自身 48 个） |
| 结构体声明 `type X = struct` | **15** | `bytes.ling:4` `type Buf = struct { n: int, cap: int, d: *byte }` | Buf/Vec/Text/Event/Queue/Log/J/List/Map/Blk/DCell/Rng/Head/Suite/Timer |
| 结构体字段 | **47** | 同上 | 宿主上限 64 字段、整尺寸 ≤4080（`lingc.c:1186`、`1194`），尾部按 8 对齐（`lingc.c:1210`） |
| 指针类型 `*T` | **236** | `dyn.ling:76` `type Text = struct { b: *Vec }` | 判据：`*` 前一个非空字符属于 `( , : > *` 且后面跟标识符 → 类型位；`b * b` 这类乘法不计 |
| 二级指针 `**T` | **8** | `args.ling:10` `var v: **byte = cast(**byte, raw_argv())` | 全在 argv/envp |
| `*void`（函数指针） | **24** | `event.ling:13` `cb: *void` | 回调一律 `*void`，靠 `cast(*Event, a)` 收回来（`event.ling:33`） |
| 带点类型名 `*mod.Type` | **15** | `json.ling:17` `kids: *list.List,` | 宿主只取**最后一段**查结构体（`lingc.c:1155-1158`），所以结构体名必须全局唯一 |
| 数组类型 `[N]T` | **3** | `linux/sys.ling:24` `var ts: [16]int` | 另：`mem.ling:102` `var g_defer: [1024]byte`、`str.ling:143` `var tmp: [24]byte` |
| 切片类型 `[]T` | **3** | `fmt.ling:7` `fn join_nums(l: []int, sep: str) -> str` | 布局 `[0]=len [8]=cap [16..]=数据`（`lingc.c:3126`） |
| 中文类型别名 | 0 | — | 编译器认 `整数/布尔/字节/文本/无`（`lingc.c:1149-1153`），库里没人用 |
| 中文标识符 | **97 处 CJK 串 / 25 个函数名** | `gui.ling:25` `fn window(标题: str) -> int`；`手机.ling:30` `fn 通知(文本: str)` | 25 = `ui.ling` 21 + `手机.ling` 4；参数名也有中文（`按钮文本`、`提示文本`…） |

### 1.2 语句与控制流

| 构造 | 次数 | 最短真实例子 |
|---|---|---|
| `while` | **114**（其中 `while true` **1**） | `args.ling:26` `while i < raw_argc() { if str.eq(at(i), name) { return true } i += 1 }`；`io.ling:78` `while true {` |
| `break` / `continue` | **16 / 13** | `event.ling:127` `if e.at > now { break }`；`glob.ling:28` `continue` |
| `elif` / `else` | **12 / 13** | `json.ling:91` `elif c == 92 { bytes.put_str(b, "\\\\") }`；`event.ling:140` `} else {` |
| `for i in a..b` | **1** | `math.ling:66` `for i in 2..n + 1 { if is_prime(i) { c += 1 } }` |
| `跳出` / `继续`（中文循环控制） | **0** | — |
| `? :` 三元 | **16** | `args.ling:21` `return c > 0 ? c - 1 : 0` |
| `return` | **431** | `args.ling:6` |
| 分号（可选） | **45** | `bytes.ling:64` `fn free(b: *Buf) { mem.free(b.d); mem.free(b) }` |
| 一行多语句（无分号） | **23** | `bytes.ling:27` `while i < b.n { nd[i] = b.d[i] i += 1 }` |
| 复合赋值 `+=` / `-=` | **159 / 18** | `args.ling:26` `i += 1`；`dyn.ling:41` `v.n -= 1`（`*=`、`/=` 0 次） |

### 1.3 表达式、运算符与内建

| 构造 | 次数 | 最短真实例子 |
|---|---|---|
| 下标读 `p[i]` | **134** | `str.ling:21` `fn at(s: str, i: int) -> byte { return s.data[i] }` |
| 下标写 `p[i] = v` | **46** | `list.ling:31` `l.d[l.n] = v` |
| 字段访问 `a.b`（读+写） | **546** | `bytes.ling:55` `fn len(b: *Buf) -> int { return b.n }` |
| ├ 其中字段写 `a.b = v` | **88** | `bytes.ling:13` `b.d = mem.alloc(c)` |
| ├ 其中 `.len` | **143** | `bytes.ling:39` `reserve(b, s.len)` |
| └ 其中 `.data` | **114** | `bytes.ling:41` `b.d[b.n + i] = s.data[i]` |
| `and` / `or` | **38 / 23** | `args.ling:33`；`args.ling:9` `if i < 0 or i >= raw_argc() { return "" }` |
| `not`（关键字） | **0** | — |
| `!`（逻辑非） | **11** | `event.ling:129` `if !e.dead {` |
| `&&` / `\|\|` | **22 / 8** | `utf8.ling:18` `if b >= 0xC2 && b <= 0xDF`；`utf8.ling:30` `if i < 0 \|\| i >= s.len` |
| 位运算 `&` `\|` `>>` `<<` | **26 / 20 / 16 / 7** | `map.ling:26` `var x = k ^ (k >> 33)` |
| `cast(` | **65** | `args.ling:10` `cast(**byte, raw_argv())` |
| ├ `cast(*T,` | 29 | `event.ling:33` `var x: *Event = cast(*Event, a)` |
| ├ `cast(int,` | 29 | `bytes.ling:53` `return cast(int, b.d[i])` |
| ├ `cast(str,` | 5 | `io.ling:87` `return cast(str, r)` |
| └ `cast(byte,` | 2 | `bytes.ling:35` `b.d[b.n] = cast(byte, v)` |
| 字符串字面量 | **314** | `args.ling:51` `io.println("参数共 " + str.num(raw_argc()) + " 个（含程序名）")` |
| 字符串拼接 `+` | **199** | 同上 |
| `null` | **59** | `bytes.ling:10` `assert(b != null)` |
| 内建 `assert(` | **32** | `bytes.ling:10` |
| 内建 `alloc(T)`（类型当值） | **5** | `event.ling:17` `var q: *Queue = alloc(Queue)` |
| 内建 `sizeof(T)` | **0** | 库里没有；只有 `lingc.ling` 自己用（`mem.alloc(sizeof(Lx))`，`lingc.ling:781`） |
| 内建 `addr_of(` | **0** | 只出现在后端：`linux/sys.ling:55` `addr_of(ts[0])` |
| 内建 `sys_raw(` | 0（common）/ **13**（linux 后端） | `linux/sys.ling:28` `return sys_raw(NR_write, fd, p, n)` |
| 内建 `call_import(` | 0（common）/ **7**（windows 后端） | `windows/sys.ling:18` `call_import("GetStdHandle", STD_INPUT_HANDLE)` |
| `raw_argc` / `raw_argv` / `raw_envp` | **10 / 1 / 3** | `args.ling:6`、`args.ling:10`、`env.ling:4` |
| `heap_base` / `heap_size` | **1 / 2** | `mem.ling:22-23` |
| `os_kind` / `os_name` | **1 / 1** | `io.ling:142-143` |
| `memcpy(` | **1** | `mem.ling:92` `memcpy(q, p, old)` |

### 1.4 引线形式构造（rt 里 0 次，只活在 `bootstrap/lingc.ling`）

快照 `1a45ff16e79e`：

| 构造 | 次数 | 首个行号 |
|---|---|---|
| `> 模块` 引入 | **7**（io bytes fs args str mem list） | 18 |
| `= 函数` | **154** | 87 |
| `: 类型`（结构体 `: Lx`） | **1** | 669 |
| `@ 声明`（顶层 48 + 局部 155） | **203** | 26 |
| `$ 赋值` | **218** | 114 |
| `! 调用` | **474** | 113 |
| `^ 返回` | **252** | 88 |
| `? 条件` | **205** | 115 |
| `\ 否则` / `\ 条件` | **45** | 184 |
| `~ 循环` | **61**（其中 `~ (跳出)` 9、`~ (继续)` 1） | 384 |
| `* x in a..b` 遍历 | **2** | 718 |

### 1.5 函数参数个数分布（`rt/common` 359 个声明）

| 参数个数 | 0 | 1 | 2 | 3 | 4 | 5 | 6 | >6 |
|---|---|---|---|---|---|---|---|---|
| 声明数 | **53** | **158** | **110** | **30** | **4** | **2** | **2** | **0** |

- 4 参：`sort.ling:30 part`、`sort.ling:45 range_qs`、`ui.ling:39 配色`、`ui.ling:100 循环`
- 5 参：`event.ling:40 add`、`glob.ling:16 match_seg`
- 6 参：`event.ling:55 every`、`event.ling:71 add_text`
- 后端 5 个 `sys.ling`（113 个声明）：0 参 40、1 参 41、2 参 22、3 参 10，**最多 3 参**
- 宿主上限 8 参（`lingc.c:3435`：`np > 8` 直接 die）；bootstrap 现在只吃 4 参（见 §5.2）

### 1.6 递归

| 位置 | 形态 |
|---|---|
| `sort.ling:45-63` | `range_qs` 自递归（`61`、`62` 行各一次），小区间 <12 转插入排序（`47-59`） |
| `json.ling:101-128` | `dump_v` 自递归（`112`、`123` 行） |

其余 357 个函数没有自递归；库内**没有互相递归**（`mem.alloc ⇄ mem.free` 不成立：`free` 只调 `push_free`）。
但有一个**编译器造出来的伪递归**：`str.eq` 里若写 `a == b`，`==` 会被编到 `str.eq` 自己（`lingc.c:5358-5365`），`str.ling:101-113` 的注释就是当年爆栈留下的记录。

### 1.7 后端 `sys.ling` 与 linux 的差异

`rt/INTERFACE.txt` 规定 21 个函数（`INTERFACE.txt:9-29`），五个后端都实现了这 21 个，另加私有助手：

| 文件 | 函数数 | 私有助手 | `sys_raw` | `call_import` | 特有构造 |
|---|---|---|---|---|---|
| `linux/sys.ling` | 22 | `unsupported` | 13 | 0 | `[16]int`/`[390]byte` 全局、`addr_of(ts[0])` |
| `windows/sys.ling` | 23 | `unsupported`、`handle_of` | 0 | 7 | `call_import("GetStdHandle", …)`、`addr_of(written)` |
| `darwin/sys.ling` | 22 | `unsupported` | 有 | 0 | 进位翻 errno（`emit_svc`，`lingc.c:2378-2386`） |
| `freebsd/sys.ling` | 22 | `unsupported` | 有 | 0 | 同 Linux 形状 |
| `wrenos/sys.ling` | 24 | `unsupported`、`write_c`、`write_stream` | 有 | 0 | 分块写 ≤127 字节（`wrenos/sys.ling:20`）、`addr_of(stage[0])` |

linux 后端自身数字：`let` 13 + `var` 2 = 15 个全局、22 个函数、`while` 2、`break` 1、字符串字面量 1（`"unknown"`，`sys.ling:65`）。
`sys.*` 在 `rt/common` 里只被 **4 个模块**直接调用、共 **27 处**：`fs` 9、`mem` 7、`time` 6、`io` 5（数法：`sys\.\w+\s*\(`，见 §2.4）。
`sys` 不放在 `rt/common` 里——它是后端目录里的模块名，靠 `search_dirs()` 的 `rt/<target>` 目录命中（`lingc.c:3651`），目标目录名来自 `g_targets[].rt`（`lingc.c:283-292`，`android` 复用 `linux`）。

---

## 2. 依赖图

**28 个模块、49 条 `import` 边、无环。**
数法：读每个 `rt/common/*.ling` 里 `^import "x"` 的行（引线 `> x` 一个都没有），按模块名去重后建图；环检测用 DFS 三色法（28 节点 / 49 边，无回边）。
`import` 行总数 49 = 边总数 49：说明**没有任何文件重复 import 同一个模块**。

### 2.1 正向表：每个模块引入谁（括号内为传递闭包大小）

| 模块 | import | 闭包 | 模块 | import | 闭包 |
|---|---|---|---|---|---|
| args | `str` | 3 | json | `bytes` `list` `mem` | 3 |
| bytes | `mem` | 1 | list | `mem` | 1 |
| dyn | `mem` `str` | 3 | map | `mem` | 1 |
| env | `str` | 3 | math | — | 0 |
| errno | `str` | 3 | mem | — | 0 |
| event | `dyn` `mem` | 4 | os | `fs` `env` `time` `str` | 7 |
| fmt | `str` | 3 | path | `bytes` | 2 |
| fs | `time` `bytes` `str` | 5 | rand | `list` `mem` | 2 |
| glob | `str` | 3 | sort | `list` | 2 |
| gui | `io` `str` | 4 | str | `mem` `list` | 2 |
| input_event | `io` `str` | 4 | test | `io` `str` `mem` | 4 |
| io | `mem` `str` | 3 | time | `mem` | 1 |
| | | | tty | `io` `str` | 4 |
| | | | ui | `gui` `io` `str` | 5 |
| | | | utf8 | `str` `bytes` `list` `mem` | 4 |
| | | | 手机 | `io` `str` | 4 |

### 2.2 反向表：谁引入它

| 被引入 | 直接引入者 | 数 |
|---|---|---|
| **mem** | bytes dyn event io json list map rand str test time utf8 | **12** |
| **str** | args dyn env errno fmt fs glob gui input_event io os test tty ui utf8 手机 | **16** |
| io | gui input_event test tty ui 手机 | 6 |
| list | json rand sort str utf8 | 5 |
| bytes | fs json path utf8 | 4 |
| time | fs os | 2 |
| dyn / env / fs / gui | event / os / os / ui | 1 each |
| args errno event fmt glob input_event json map math os path rand sort test tty ui utf8 手机 | —（只能被应用直接引入） | 0 |

传递闭包（有多少模块直接或间接依赖它）：**mem 26、list 21、str 17**、io 6、bytes 5、time 2、dyn/env/fs/gui 各 1。

### 2.3 树（一个典型应用的展开）

```
main.ling
├─ io ──────────── mem, str ──(str: list, list: mem)
├─ fs ──────────── time ── mem
│    ├─ bytes ──── mem
│    └─ str ────── mem, list
├─ args ────────── str ── mem, list
├─ utf8 ────────── str, bytes, list, mem
├─ json ────────── bytes, list, mem
├─ os ──────────── fs, env, time, str
├─ ui ──────────── gui ── io, str
└─ event ───────── dyn ── mem, str
```
最深 5 层：`ui → gui → io → str → list → mem`。
**无环**——这既是好消息（链接顺序可以拓扑排），也说明「库函数互相调用顺序」的麻烦只存在于 `mem` 的懒初始化（`mem.ling:20-26`，`alloc` 第一行调 `init()`，`mem.ling:43-44`）。

### 2.4 图外的暗边：用了但没 import 的模块（9 个文件）

宿主靠两件事兜着：`build()` 无条件补载 `sys,mem,str,io`（`lingc.c:4749-4752`），以及 `name_score()` 的**短名兜底**（同名短函数给 1 分，`lingc.c:2562-2570`）。

| 模块 | 缺的 import | 使用次数 |
|---|---|---|
| `mem.ling` | **io、sys 一个都没 import（全文件 0 个 import）** | io 27、sys 7（`mem.ling:106-174`） |
| `fs.ling` | `mem` | 1 |
| `time.ling` | `str` | 2（`str.pad0`、`str.num`）+ sys 6 |
| `args.ling` | `io` | 5 |
| `path.ling` | `str` | 5 |
| `io.ling` | `sys` | 5 |
| `bytes.ling` / `json.ling` / `list.ling` | `str` | 2 / 2 / 2 |

`mem.ling` 是最刺眼的：`mem.ling:106-149` 整段用 `io.print` / `io.nl` / `sys.exit`，文件最上面却一行 import 都没有——**按 import 闭包做链接的自举编译器会在这里缺符号。**

---

## 3. 自举编译器最小编译集

### 3.1 `bootstrap/lingc.ling` 直接用到什么

快照 `1a45ff16e79e`（2174 行 / 154 函数 / 48 个 `@` 全局）：`> 引入` **7 个模块**，`模块.函数` 去重后 **24 对**。

| 模块 | 用到（调用次数） |
|---|---|
| list | `get`×38、`push`×33、`new`×31、`len`×19、`clear`×6、`pop`×2、`set`×2 |
| str | `hash`×26、`cat3`×11、`num`×8、`slice`×2、`from_bytes`×1 |
| bytes | `put`×19、`len`×16、`new`×4、`at`×3、`put_le32`×1、`put_str`×1 |
| io | `println`×6 |
| args | `get`×2、`user_count`×2 |
| fs | `read`×1、`write_bytes`×1 |
| mem | `alloc`×2 |

数法：对去注释后的代码跑 `(?<![\w.])(\w+)\.(\w+)\s*\(`，按 `(模块,函数)` 去重。
注意这 24 对**跨 3 次快照都没变**（1733/1931/2174 行三次测量一致），可以作为稳定基线。

### 3.2 按依赖闭包算的最小模块集：9 个模块

`io → mem,str`；`bytes → mem`；`fs → time,bytes,str`；`time → mem`；`str → mem,list`；`list → mem`；`args → str`；再加强制后端 `sys`。

**最小集 = `sys, mem, str, list, bytes, io, fs, time, args`**

| 模块 | 函数声明数 | 模块 | 函数声明数 |
|---|---|---|---|
| sys（linux 后端） | 22 | bytes | 11 |
| mem | 16 | io | 27（19 个唯一名） |
| str | 27 | fs | 12 |
| list | 14 | time | 11 |
| args | 10 | **合计** | **150** |

### 3.3 真正被调用到的函数：42 个（调用图可达）

数法：把每个函数体按花括号配对抠出来，扫 `模块.函数(` 与裸 `名字(`；裸名先在本模块内解析，否则在唯一同名候选模块里解析；从 lingc.ling 的 24 个入口做 BFS，直到不动点。

| 模块 | 可达函数（42 个） |
|---|---|
| args (3) | `at` `get` `user_count` |
| bytes (7) | `at` `len` `new` `put` `put_le32` `put_str` `reserve` |
| fs (4) | `mode_of` `open` `read` `write_bytes` |
| io (2) | `println` `put` |
| list (8) | `clear` `get` `grow` `len` `new` `pop` `push` `set` |
| mem (5) | `alloc` `free` `init` `push_free` `zero` |
| str (8) | `cat3` `concat` `from_bytes` `from_cstr` `hash` `make` `num` `slice` |
| sys (5) | `close` `open` `read_file` `write` `write_str` |

几条关键跳：
- `io.println → io.put → sys.write_str → sys.write`
- `str.num → str.make → mem.alloc → mem.init / push_free / zero`
- `str.cat3 → str.concat → str.make`
- `args.get → args.at → str.from_cstr → str.from_bytes → str.make`
- `fs.write_bytes → fs.open → fs.mode_of + sys.open/sys.close/sys.write`
- `list.push → list.grow → mem.alloc/mem.free`

### 3.4 编译器自己硬编码要调的运行时函数（绕不过）

| 运行时函数 | 什么时候被编进来 | 宿主位置 |
|---|---|---|
| `io.fail` | 每条 `assert(...)`（库里 **32** 处），消息是 intern 的 `"断言失败 文件:行"` | `lingc.c:3068-3080`（3077） |
| `mem.alloc` | `alloc(T)`、`slice(T,n)`、切片/数组字面量 | `lingc.c:3120`、`3135` |
| `mem.omem` | `alloc` 返回 null | `lingc.c:2336` |
| `mem.nul_at` | 空指针解引用检查（1 参：位置串） | `lingc.c:2454`、`3018`、`5258` |
| `mem.oob_at` | 下标越界（3 参：i、n、位置串） | `lingc.c:2475` |
| `mem.divz` | 每次 `/` `%` 前的除零检查 | `lingc.c:5321`、`5416` |
| `mem.defer_push` / `defer_base` / `defer_run` | 函数体里有 `defer` | `lingc.c:3409`、`3448`、`3456` |
| `str.eq` | 对 `str` 用 `==` / `!=` | `lingc.c:5358-5365`（5363） |
| `str.concat` | 对 `str` 用 `+` | `lingc.c:5367-5373`（5371） |
| `sys, mem, str, io` 自动补载 | 程序不写 import 也必须有 | `lingc.c:4749-4752` |

---

## 4. 宿主是怎么做的（读 `src/lingc.c` 得出）

### 4.1 模块名 → 文件路径

| 机制 | 函数 | 行号 |
|---|---|---|
| 目标表：6 个目标，`rt` 列决定后端目录；`android` 复用 `linux` | `g_targets[]` | `lingc.c:283-292`（android 见 287） |
| 目标目录名 | `target_dir()` → `TG->rt` | `lingc.c:3611` |
| 搜索目录顺序：`-I` → `LINGPATH`（Windows 用 `;`）→ `./libs` → `./pkgs` → `$HOME/.ling/lib` → `<linghome>/<rt>` → `<linghome>/common` → 源文件所在目录 | `search_dirs()`，`MAXDIRS = 16` | `lingc.c:3623-3660`（3622、3651、3652、3653-3658） |
| 模块名里 `.` 换 `/`（`pkg.mod` → `pkg/mod`） | `locate_module()` | `lingc.c:3699-3720`（3704） |
| 每个目录试两个候选：`<dir>/<dotted>.ling`，再 `<dir>/<dotted>/main.ling`（包主模块） | 同上 | `lingc.c:3709-3714` |
| 读文件 → UTF-8 校验 → 词法 | `mod_load()` / `read_file()` / `check_utf8()` / `lex_run()` | `lingc.c:3746-3754`、`3594`、`667`、`686` |

### 4.2 `模块.函数` 怎么变成「最终符号」

| 机制 | 函数 | 行号 |
|---|---|---|
| 登记：符号名就是字符串 `"<模块>.<函数>"` | `reg_funcs_module()`：`snprintf(qn,"%s.%s", m->name, d->name)` | `lingc.c:3827-3848`（3835） |
| 同一个串挂到内部标签上（`--verbose` 的符号表用它） | `lbl_name()` | `lingc.c:3839` |
| 全局变量同理：`"<模块>.<变量>"` | `reg_globals_module()` | `lingc.c:3850-3900`（3858） |
| **产物里没有符号表**：`.symtab` 一个字节都不写，名字只在编译期做解析、`--verbose` 时打印 | `write_elf_impl()` / `build()` | `lingc.c:4034`、`4826-4835`（grep `symtab` 无命中） |
| 调用点只是 `bl 本函数标签` | `gen_call()` | `lingc.c:3189` |
| 名字解析：`a.b.c` 递归拼成点号串 | `qualified_name()` | `lingc.c:2534-2545` |
| 打分：3 = 完全相等或 `本模块.短名`；1 = 仅短名相同（跨模块兜底）；0 = 不匹配 | `name_score()` | `lingc.c:2562-2570` |
| 选重载：先按实参个数硬卡，再按类型 exact / assignable 两档 | `resolve_call()` | `lingc.c:2572-2596`（2581、2587-2591） |
| UFCS：`x.f(a)` 且 f 不是字段 → 去 `type_home(x)` 找 `f(x,a)` | `type_home()` / `ufcs_resolve()` | `lingc.c:985-991`、`2622-2639` |
| `type_home`：`str`→`"str"`，指针剥一层，结构体→定义它的模块 | 同上 | `lingc.c:987-989` |

### 4.3 结构体布局怎么登记

| 机制 | 函数 | 行号 |
|---|---|---|
| **解析前先预登记**类型名（允许先用后写、允许跨模块 `*list.List`）：扫 token `type IDENT =` 或行首 `: IDENT` | `mod_load()` | `lingc.c:3759-3774`（3761-3766） |
| 登记时把 `sd->mod = 当前模块名`（UFCS 靠它） | 同上 | `lingc.c:3772`、`1651`、`1909` |
| 填字段（经典形式）：`name: Type,` | `parse_struct_body_into()` | `lingc.c:1199-1211` |
| 填字段（引线形式）：每行 `名字 类型` | `lead_struct_body()` | `lingc.c:1658-1673` |
| 字段偏移与对齐：`elem_size`（byte/bool = 1）→ 偏移向上对齐 → `size = off + es`；字段 ≤64、总尺寸 ≤4080 | `struct_add_field()` | `lingc.c:1185-1196`（1186-1194）、`elem_size()` `942` |
| 整体按 8 字节收尾 | 同上 | `lingc.c:1210`、`1672` |
| 查类型：**按裸名全局查**（所以结构体名必须全工程唯一） | `struct_lookup()` | `lingc.c:929-931` |
| 查字段偏移 | `struct_field()` | `lingc.c:2126-2130` |
| `sizeof`/`alloc` 用的尺寸 | `type_size()` → `sd->size` | `lingc.c:943-952` |
| 类型语法：`*T` / `[N]T` / `[]T` / 点号类型取最后一段 / 中文类型名 | `parse_type()` | `lingc.c:1144-1182`（1171 / 1172-1178 / 1174 / 1155-1158 / 1149-1153） |
| 重复定义检查 | `parse_file()` | `lingc.c:1902-1903` |

### 4.4 `> 模块` / `import "x"` 怎么去重

| 机制 | 函数 | 行号 |
|---|---|---|
| 经典形式产生 `D_IMPORT` | `parse_file()` | `lingc.c:1885-1891` |
| 引线形式产生 `D_IMPORT`（`>` 后跟字符串或标识符） | `lead_decl()` | `lingc.c:1711-1719` |
| 装载前按**模块名**去重（不按路径）：`if (mod_find(d->name) >= 0) continue;` | `follow_imports()` | `lingc.c:3737` |
| 更早一道：`mod_load()` 在自己解析之前先扫 token 装载依赖，同样 `mod_find(dep) >= 0 → continue` | `mod_load()` | `lingc.c:3779-3793`（3788） |
| 模块表上限 64 | `g_mod[64]` / `g_nmod` | `lingc.c:3581`、`3810` |
| 根模块名固定叫 `main`（不管文件叫什么） | `build()` | `lingc.c:4748` |
| 入口函数：`func_find("main")`，找不到就找 `"main.main"` | `gen_start()` | `lingc.c:4725-4740` |
| 强制补载 `sys,mem,str,io` | `build()` | `lingc.c:4749-4752` |

### 4.5 顺带的几个硬上限（登记期就会 die）

| 上限 | 值 | 位置 |
|---|---|---|
| 函数总数 | 512 | `lingc.c:1972`（`MAXFUNCS`），命中点 `3832` |
| 全局变量总数 | 512 | 同上（`MAXGLOBALS`），命中点 `3855` |
| 单函数局部变量 | 512 | 同上（`MAXLOCALS`），命中点 `2142` |
| 结构体 | 256 | `g_structs[256]`，`lingc.c:880`、`1648`、`1905` |
| 类型 | 4096 | `g_types[4096]`，`lingc.c:879` |
| 数据项 | 4096 | `g_item[4096]`，`lingc.c:2071` |
| 形参个数 | 8 | `gen_func()`，`lingc.c:3435` |
| 单函数栈帧 | 4088 字节 | `gen_func()`，`lingc.c:3464` |
| 模块数 | 64 | `lingc.c:3810` |

---

## 5. 风险与坑（按「会挡住自举」的严重度排）

### 5.1 方言分裂：rt 是经典形式，bootstrap 只会引线形式（最硬的一道墙）

- 实测：`rt/**/*.ling` 33 个文件里，行首引线标记 **0 行**；`rt/common` 全部是 `import "x"` + 花括号 + 可选分号。
- `bootstrap/lingc.ling` 的顶层只认 `> : = @` 四种开头（快照内 `lingc.ling:2143`：`顶层只认 '> 引入'、': 结构体' 和 '= 函数'`），语句必须带 `$ ! ^ ? \ ~ *` 行首标记。
- 宿主的对照实现：方言判据 `lead_style()`（`lingc.c:1541-1547`），经典解析器 `parse_file()`（`1881-1966`）+ `parse_stmt()`（`1409-1526`）+ `parse_expr()`/`parse_bin()`（`1341-1367`）。
- **结论**：在 bootstrap 里实现经典形式（或让 rt 支持引线形式）之前，它一个 rt 库也编不了。这不是「特性缺失」，是「前端缺失」。

### 5.2 参数上限 4 / 类型重载缺失

- bootstrap 自己写死：超过 4 个实参就 `fail("'" + name + "' 给了 … 个参数，超过 4 个（寄存器不够）")`（`lingc.ling:1431`，快照 `1a45ff16e79e`）。
- 但 rt 里有 **4 个函数超过 4 参**：`event.ling:40 add`(5)、`event.ling:55 every`(6)、`event.ling:71 add_text`(6)、`glob.ling:16 match_seg`(5)。`event` 和 `glob` 不在 §3.2 的最小集里，但「编全库」一定会撞。
- 宿主 ABI 上限是 8（`lingc.c:3435`），x0..x7，压栈顺序见 `gen_call()`（`lingc.c:3187-3189`）——bootstrap 要对齐到 8 而不是 4。
- **重载**：rt 359 个声明只有 351 个唯一名，8 个是重载（`io.print` ×4 = `io.ling:11-14`，`io.println` ×5 = `io.ling:16-20`，`io.print2` ×2 = `io.ling:25-26`）。bootstrap 现在只有「名字哈希 + 参数个数」两张表，`io.print(1)` 与 `io.print("a")` 会被当成同一个函数；而 `io.ling:12-14` 的 `print(int)` / `print(bool)` / `print(*void)` 连参数个数都一样，只能靠类型区分（宿主 `resolve_call()`，`lingc.c:2572-2596`）。

### 5.3 隐式依赖 + 编译器硬编码的运行时钩子

- `mem.ling` 全文件 **0 个 import**，却用 `io.*` 27 次、`sys.*` 7 次（`mem.ling:107-149`）；另外 8 个文件也有缺 import 的跨模块调用（§2.4，共 9 个文件）。
- 宿主怎么没炸：`build()` 无条件补载 `sys,mem,str,io`（`lingc.c:4749-4752`）+ `name_score()` 的短名兜底（`lingc.c:2567-2568`）。
- bootstrap 若按 `>` 的闭包链接，`mem.ling` 会缺 `io.print` / `sys.exit`；必须复刻「短名兜底」和「sys/mem/str/io 必载」两条规则。
- 还有一批编译器**自己**要调的函数（§3.4）：`io.fail`、`mem.alloc/omem/nul_at/oob_at/divz/defer_*`、`str.eq`、`str.concat`。少一个就是 `call_runtime()` 里那句 `内部需要运行时函数 'x'`（`lingc.c:2355`）。

### 5.4 函数总数会撞 512 的登记上限

- 登记期上限 `MAXFUNCS = 512`（`lingc.c:1972`），`reg_funcs_module()` 里硬 die（`3832`），**发生在 DCE 之前**（登记 4754 → DCE 4786），所以「死代码会被剔掉」救不了登记。
- 把 rt 全库链进一个产物：`rt/common` 359 + 后端 sys 22 = **381**；再加 bootstrap 自己的 154（快照 `1a45ff16e79e`）= **535 > 512** → `函数过多`。
- 只按 §3.2 的最小集（150）+ bootstrap 154 = **304**，安全。所以链接策略必须是「按需」，不能「全库」。

### 5.5 `str` 的语义是编译器内建的，而 `str.ling` 又反过来依赖这个内建

- 宿主把 `str == str` 编成 `str.eq`（`lingc.c:5358-5365`），`str + str` 编成 `str.concat`（`5367-5373`）。
- `str.ling:101-113` 的注释写着：`str.eq` 里**不能**用 `a == b`，否则就是自我无限递归（当年真的爆栈）。bootstrap 必须同时做到「`==` 降级到 `str.eq`」和「编 `str.eq` 本身时不要再降级这么一次」。
- 库对 `+` 的依赖极重：字符串拼接 **199 次**、字面量 **314 个**（§1.3）。bootstrap 现在的表达式只支持整数运算（其文件头注释：`表达式：整数、名字、调用、+ - * / %、比较、一元负号、括号`）。

### 5.6 字符串常量池与 `str` 的内存布局

- 宿主：`intern_str()` 按内容去重，布局 `[0..8)=len(8 字节小端)` + 正文 + 1 字节 NUL（`lingc.c:2242-2255`），`str` 值就是**头指针**；`s.len` 读 `[0]`，`s.data` 是 `+16`（`lingc.c:2415-2417`）。
- 库侧同一份布局：`str.ling:10` `type Head = struct { n: int }`，`str.make()` 分配 `n+9`（`str.ling:13`），`p[8+n] = 0`（`str.ling:17`）。
- bootstrap 现在是「字符串进 data 段 + 回填绝对地址」（`g_str_pos`/`g_str_off` + `bytes.put_str` + `bytes.put(…,0)`）。它必须**把长度 8 字节前缀也写进去**，否则 `s.len` 读到的是正文前 8 字节。
- 另外 `io.read_line` 会手工拼 `str`（`io.ling:81-87`：`mem.alloc(n+9)`、`cast(*Head, r)`、`r[8+n]=0`、`cast(str, r)`）——自举编译器必须让 `cast(*Head, p)`、`cast(str, p)` 这两条指针重整语义成立。

### 5.7 结构体布局「恰好一致」，但不是保证

- 宿主规则：标量 8 字节槽；byte/bool 在结构体/数组里占 1 字节（`lingc.c:942`），字段按自身大小对齐，整体按 8 收尾（`1187-1193`、`1210`）。
- bootstrap 现在的规则是**每字段 8 字节**（`lingc.ling:1233` 注释：`sizeof(类型)：按本编译器自己的布局算（字段每 8 字节）`）。
- 我把 rt 的 15 个结构体逐个人工核对过：**两种规则下偏移与总尺寸全部相同**（例：`Buf` 24、`Vec` 24、`Text` 8、`Event` 64、`Queue` 24、`Log` 24、`J` 40、`List` 24、`Map` 40、`Blk` 16、`DCell` 16、`Rng` 8、`Head` 8、`Suite` 40、`Timer` 16）。
  原因是这些结构体里 `bool` 字段都排在最后、没有「两个连续 byte/bool」，也没有数组字段，8 字节对齐把差异吞掉了。
  **这是巧合。** 一旦有人加 `struct { a: byte, b: byte }`（宿主 2→8，bootstrap 16）或数组字段，`mem.alloc(24)` 这类硬编码尺寸（`bytes.ling:9`、`dyn.ling:13`、`list.ling:9`、`map.ling:8`、`json.ling:22`、`event.ling:17`、`test.ling:12`、`fs.ling:67`、`time.ling:27`、`rand.ling:8`）就会错位。
- 还有一条：结构体名是**全局唯一**的（`struct_lookup()` 按裸名查，`lingc.c:929`），`*list.List` 只取最后一段（`1155-1158`）。bootstrap 若按模块分表存结构体，跨模块类型名会对不上。

### 5.8 全局初值与 `let` 常量

- 宿主：全局初值先试编译期折叠 `fold_const()`（`lingc.c:3493-3537`，支持数字/`null`/字符串/`sizeof`/裸数字后跟 + - * / % << >> & | ^、取负），折叠不了就落到 `__ling_init` 里运行期赋值（`g_pinit`，`3890`、`3902-3948`）。
- 库里有 43 个顶层全局（§1.1），其中 `errno.ling:74-85` 的 12 个 `let` 当哨兵常量用、`fs.ling:8-11` 的 4 个旗标当 `mode_of()` 的比较值（`fs.ling:17-21`）——如果自举编译器把它们当普通变量而不是常量，`if flags == WRITE` 仍然对（变量比较也成立），但 `@ g_ret_lab int = 0 - 1` 这种「负数初值」在只有正数字面量的前端里必须靠 `0 - 1` 折叠（`lingc.ling:67`）。
- 顺序风险：`mem.init()` 是懒初始化（`mem.ling:20-26`），`mem.alloc` 第一行就调它（`mem.ling:43-44`）；而 `io.in_buf` 之类的全局是 `null` 起步（`io.ling:46`），第一次读时才 `mem.alloc`（`io.ling:55`）。也就是说**全局区全零是可依赖的前提**，产物里 `.bss` 必须清零交给内核（宿主靠 `SEG_BSS`，`lingc.c:3893`）。

### 5.9 小事但会绊人

| 坑 | 数字 | 例子 |
|---|---|---|
| 语句以换行分隔、分号可选、一行可写多条 | 一行多语句 23 处 / 分号 45 处 | `bytes.ling:27` `while i < b.n { nd[i] = b.d[i] i += 1 }` |
| 复合赋值 | `+=` 159、`-=` 18 | `args.ling:26` |
| 中文标识符（含参数名） | 97 处 / 25 个函数名 | `gui.ling:25`、`ui.ling:39 配色(win,主色,背景,文字)` |
| `cast` 四种目标 | `*T` 29、`int` 29、`str` 5、`byte` 2 | `io.ling:87`、`bytes.ling:35` |
| `&&`/`\|\|` 短路 | 22 / 8 | `utf8.ling:18`、`utf8.ling:30`；宿主实现 `lingc.c:5347-5356` |
| 位运算 | `&` 26、`\|` 20、`>>` 16、`<<` 7 | `map.ling:26`、`str.ling:166` |
| 指针 + 整数（地址运算） | 多处 | `mem.ling:33` `cast(*byte, p) + words * 8`；宿主 `lingc.c:5374-5384` |
| `alloc(T)` 类型当值 | 5 | `event.ling:17` |
| 数组/切片字面量 | 3 / 3 | `fmt.ling:7` `[]int`；`mem.ling:102` `[1024]byte` |

---

## 6. 一页速查

| 问题 | 答案 |
|---|---|
| rt 有多少模块 | `rt/common` **28**，后端 `sys.ling` **5**（共 33 个 `.ling`） |
| rt 有多少函数 | **359** 个声明 / **351** 个唯一名；后端 **113** |
| rt 用到哪些方言 | 全是**经典形式**（`import "x"` + 花括号）；行首引线标记 **0** 行 |
| 依赖有环吗 | **没有**。28 节点 / 49 条边 |
| 谁被最多次依赖 | `mem` 12 直接 / 26 传递；`str` 16 直接 / 17 传递；`io` 6 |
| 用得多但没 import 的 | `mem.ling`（io 27 次、sys 7 次，0 个 import），共 9 个文件 |
| bootstrap 直接用到的库 | 7 个模块、**24** 对 `模块.函数` |
| 自举最小模块集 | **9 个**：`sys mem str list bytes io fs time args`（150 个声明） |
| 真正被调到的函数 | **42** 个（调用图可达） |
| 自举三大坑 | ①方言分裂（rt 经典 / bootstrap 引线）②参数上限 4 与重载缺失（359→351，`io.print`×4）③隐式依赖 + 编译器硬编码的 `io.fail`/`str.eq`/`str.concat`/`mem.*` 钩子，外加 `MAXFUNCS=512` 撞顶（全库 381＋自身 154＝535） |
