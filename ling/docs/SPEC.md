# 翎 (Ling) 语言规范 v1.7.0

代号：**翎**（鸟羽之翎，WrenOS 是一只鹪鹩）。文件名后缀 `.ling`，编译器 `lingc`。
本规范对着实现写，不写实现里没有的东西。

---

## 1. 词法

* 源码必须是**合法 UTF-8**：残缺的多字节序列（截断的汉字、半个 `※`/`「`）在加载时就被拒绝，
  报错精确到行与字节 —— 不放进来是为了让后面所有阶段的报错都是干净文本。
* 标识符、字符串里的中文都不影响编译。
* 注释：`# 到行尾`、`// 到行尾`、`/* 块 */`、`※ 到行尾`。文件首行的 `#!` 会被跳过（脚本用法）。
* 标识符：`[A-Za-z_\u0080-\uFFFF][A-Za-z0-9_\u0080-\uFFFF]*` —— 词法器按字节判定，`>= 0x80` 的字节都算标识符字符，所以 **中文/日文标识符是一等公民**。中文形式使用的标点会自动切断标识符。
* 翎的正式代码形式是中文关键字；ASCII 关键字继续作为兼容别名。`函数`、`设`、`可变`、
  `如果`、`另若`、`否则`、`当`、`循`、`于`、`步`、`返回`、`打断`、`继续`、`缓行`、
  `类型`、`结构`、`引入`、`真`、`假`、`空`、`与`、`或`、`非`、`的`均可直接使用
  （`另若`=`elif`、`打断`=`break`、`继续`=`continue`、`缓行`=`defer`；
  以 `src/lingc.c` 的 `keywords[]` 为唯一真源）。
* 引线形式有十二个行首标记（`>` `:` `=` `@` `$` `!` `^` `?` `\` `~` `*` `#`），但
  **判定一个文件是不是引线形式只看四个**：任一逻辑行首是 `^` `$` `\` `@` 之一，
  整文件就按引线解析（`lead_style()`）；其余标记只在已经走引线解析之后才有专义。
* 字面量形式也支持 `「文本」`，成员访问支持 `对象 的 字段`，返回箭头支持 `→`；`。`/`；`，`、`：`、`（` `）`、`【` `】` 分别等价于 ASCII 标点。
* 整数：`123`、`0xFF`、`0b1010`、`0o755`，可含 `_` 分隔；字面量类型是 `int`（64 位有符号，
  编译期按无符号收集、使用处按有符号解释）。
* 字符：`'a'` 是一个 `int`（该字符的字节值）。`'\n'`、`'\t'`、`'\x1b'` 等转义可用；
  `\{` `\}` 保留原样（给以后的插值留位）。
* 字符串：`"..."` 或 `「...」`，转义同上。字符串是**不可变**的 `str` 值。
* 中文类型别名：`整数`=`int`、`布尔`=`bool`、`字节`=`byte`、`文本`=`str`、`无`=`void`。
* **中文关键字按「词」识别**：词法器先取最长标识符串再查关键字表，所以关键字必须与前后文分开。
  两个直接好处：① 含关键字的复合词仍是合法标识符（`真值`、`用户的`、`如果数` 都不受影响，
  中文本来就不分词写）；② v1.0 时代的中文命名不会因为加了关键字而失效。
  代价是 `p的x` 是一个标识符而不是成员访问 —— **成员访问要留空格**：`p 的 x`。
* ASCII 关键字兼容形式：
  `fn let var if elif else while for in by return break continue defer type struct
   import true false null and or not`
  （`and`/`or`/`not` 是 `&&`/`||`/`!` 的同义词；中文形式见上一条说明。）
  注意两处**与实现对齐的更正**：① 没有 `to` 这个关键字（循环上界用 `..`，步长用 `by`）；
  ② `as` 虽被词法器登记，但语法层从不消费它 —— 转换只有 `cast(T, x)` 一种写法，
  别在代码里用 `as`。
* 报错里的 token 用名字而非编号：`期望 )` 而不是 `期望 token 30`。
* 语句可以不带 `;`。换行本身没有语义，因此**一元 `-`/`+` 开头的续行会被当成减法/加法**；
  跨行写长表达式请用括号包起来，或者把运算符留在行尾。

## 2. 语法（EBNF）

```text
program   := ( import | typedef | gvar | fn )*
import    := "import" STRING
typedef   := "type" IDENT "=" ( "struct" "{" field* "}" | type )
field     := IDENT ":" type [ "," | ";" ]
gvar      := ( "let" | "var" ) IDENT [ ":" type ] [ "=" expr ]
fn        := "fn" IDENT "(" [ param { "," param } ] ")" [ "->" type ] block
param     := IDENT ":" type

type      := "int" | "bool" | "byte" | "str" | "void" | "fnptr"
           | "*" type | "[" INT "]" type | "[" "]" type | IDENT | IDENT "." IDENT

block     := "{" stmt* "}"
stmt      := block | "let"/"var" 声明 | lvalue 赋值 | expr
           | "if" expr block ("elif" expr block)* ["else" block]?
           | "while" expr block
           | "for" IDENT "in" expr [".." expr ["by" 常量]] block
           | "return" [expr] | "break" | "continue" | "defer" stmt
lvalue 赋值 := lvalue ("=" | "+=" | "-=" | "*=" | "/=" | "%="
                       | "&=" | "|=" | "^=" | "<<=" | ">>=") expr
           | lvalue "++" | lvalue "--"        # 自增自减是**语句**，不是表达式
expr      := ternary | binop
primary   := INT | STRING | "true" | "false" | "null" | IDENT
           | "(" expr ")" | "[" {expr [, expr]} "]"        # 数组字面量 -> 堆上切片
postfix   := primary | call | index | field | "++" | "--"
unary     := "-" | "!" | "not" | "~" | "*" | "&"  unary
```

二元优先级（高 → 低）：`* / %` › `+ -` › `<< >>` › `< <= > >=` › `== !=` › `&` › `^` › `|` ›
`and &&` › `or ||` › `?:`。

## 2.5 引线形式（v1.4 起）

同一门语言的第二种书写形式：**每个逻辑行以「一个标点 + 空白」开头**，标点即
这一行的角色。字符全部取自标准键盘，不引入任何生僻符号；块用缩进表示，
不用花括号。标记**只在逻辑行首**有专义 —— 行中的 `* ~ > ? : =` 仍是原来的运算符，
所以两种形式可以在同一份源码里混写，v1.0 的代码一个字都不用改。

```text
lead-file    := lead-decl*
lead-decl    := "> " IDENT                      -- 引入模块（等价 import "IDENT"）
              | ": " IDENT [ lead-field* ]      -- 定义类型（缩进字段：名字 类型）
              | "= " IDENT [ "(" param {"," param} ")" ] [ type ] lead-block
              | "@ " IDENT [ type ] [ "=" expr ]  -- 顶层变量
lead-block   := 若干「缩进比声明行更深」的 lead-stmt
lead-stmt    := "@ " IDENT [ type ] [ "=" expr ]     -- 声明变量
              | "$ " lvalue ("="|"+="|…|) expr       -- 赋值
              | "! " expr                            -- 调用 / 表达式语句
              | "^ " [expr]                          -- 返回
              | "? " expr lead-block [ lead-else ]   -- 条件
              | "\" [expr] lead-block                -- 否则 / 否则若（可多级）
              | "~ " expr lead-block                 -- 循环
              | "~" "(" ("跳出"|"继续") ")"           -- 跳出 / 继续
              | "* " IDENT "in" expr [".." expr] ["by" expr] lead-block
lead-else    := "\" lead-block | "\" expr lead-block
```

规则：

1. **块的边界 = 缩进。** 一块是「紧随其后的、缩进更深的所有行」；同一块内
   所有语句的缩进必须一致（不一致报「这一行第 N 列，块内上一行第 M 列」）。
   `\`（否则）必须和它的 `?` 写在同一列。
2. **标记只在行首生效。** 表达式续行不受影响：`^ 0` 里的 `^` 是返回，
   而 `a ^ b` 里的 `^` 依旧是异或；`*` 在行首是遍历，在行中是乘/解引用。
   唯一由行首带来的限制：在引线形式里，`? : = ~ * ^ > @ $ \` 这些**标记字符
   不能用来起一个续行的行首**（那是语句开头的位置）。把运算符留在上一行行尾即可。
3. **一条语句一行。** 同一行的标记后面不能再跟第二条语句（会报「这一行末尾多了 …」）。
4. **`@` 声明的是可重新赋值的变量**（`$` 用来赋值）。要不可变语义请用经典形式的 `let`。
5. `> io` 与 `import "io"` 完全等价；`= f(a int, b int) int` 与
   `fn f(a: int, b: int) -> int` 完全等价。
6. 遍历的上界必须是整数：`* k in 0..8`、`* k in n`（= `0..n`）。
   遍历数组/切片/字符串请写 `* i in 0..len(xs)` 并在循环体里取 `xs[i]`
   —— 上界不是整数时编译器会明确报错，而不是生成一个跑不完的循环。
7. 形式的判定按**文件**进行：文件里出现行首的 `^ $ \ @` 之一即为引线形式
   （这四个在经典形式里不可能出现在行首）。判定之后整份文件按引线规则解析。

## 3. 类型系统

| 类型 | 大小 | 值表示 |
|---|---|---|
| `int` `bool` `byte` | 变量槽 8 字节；数组/结构体里的 `byte` 是 1 字节 | 直接值，`bool` 只认 0/1 |
| `*T` `*void` `fnptr` | 8 | 地址。`*void` 可与任意指针互转 |
| `str` | 8 | 指向 `{ len:int, 字节..., 0 }` 的头指针（带 NUL，WrenOS 直接可用） |
| `[]T` 切片 | 8 | 指向 `{ len:int, cap:&data, 元素... }` 的头指针 |
| `[N]T` 定长数组 | `N × sizeof(T)` | **地址即值**（聚合类型规则） |
| `struct` | 8 字节对齐后的字段和 | **地址即值** |

规则要点：

1. **聚合类型的「值」就是它的地址。** 因此 `p.x` 对结构体变量和结构体指针写法统一为 `.`，
   编译器按类型自动决定要不要解引用。
2. **聚合类型作形参 = 传引用**（不复制），函数里改字段就是改调用方那个；
   聚合类型之间赋值 = 一次整体拷贝（编译器自带的 `__memcpy` 支持例程）。
   聚合类型不能作为函数返回值（返回 `*T` 即可）。
3. **不做 int→bool 隐式转换。** `if n { }` 是错误，必须 `if n != 0 { }`。
   `!x` 对 `bool`、指针、`str`、切片都成立（含义是「等于 0 / null / 空指针」）。
4. 指针算术带类型：`p + 1` 前进 `sizeof(*p)` 个元素；`p - q` 返回**元素个数差**；
   `*void` 当容器取下标时按 `byte` 解释。
5. 类型转换只有 `cast(T, x)`：字面保持（同宽互转）、整数截断到 `byte`、
   `int↔指针` 互转。没有隐式窄化。
6. 重载：同名函数可按参数类型/个数重载。调用点的解析优先级是
   「完全限定名相等 / 本模块同名」>「短名相同」；后者若产生多个候选则报错，
   用限定名消歧。**内建函数名是保留字**，模块里若定义了同名函数（如 `mem.alloc` 的
   短名 `alloc`），在本模块内调用它必须写限定名。
7. **类型可以先用后写**：编译器在解析每个文件前预登记该文件里所有 `type X = struct`，
   所以 `fn f(t: *Timer)` 写在 `type Timer = struct {...}` 之前也合法；结构体字段里也允许
   `*自身名字`（链表节点要这个）。找不到定义时报「未知类型」，不会去猜。
8. 模块：`import "io"`。查找顺序见 §8 的完整八段（`-I` → `LINGPATH` → `./libs` →
   `./pkgs` → `~/.ling/lib` → `rt/<目标>/` → `rt/common/` → 源文件同目录）——
   以 `src/lingc.c` 的 `search_dirs()` 为唯一真源。
   模块内成员对外是 `mod.name`；结构体名全局唯一（一个命名空间），
   所以 `list.List` 这种限定写法会被解析到那个唯一的 `List`。

### 3.6 方法式调用（UFCS）
`x.f(a…)` 当 `x` 的类型上没有字段 `f` 时，按**接收者类型的归属模块**解析成 `f(x, a…)`：

* 归属模块：结构体 = 定义它的模块（`type Buf` 写在 `bytes` 里 ⇒ `b.put(7)` 即 `bytes.put(b, 7)`）；
  `str` ⇒ `str` 模块；`int/bool/byte/*T/[]T` 不支持 UFCS。
* 字段优先：`s.data`、`v.x` 是真字段，不会被当成方法。
* 模块名打头（`io.println`）永远走限定调用，不参与 UFCS。
* `x.f` 不带括号且无同名字段 ⇒ 取该方法的地址（fnptr），可以当参数传走。

所以翎不需要"把函数塞进类型里"：类型只管数据布局，方法就是第一个参数长这样的函数。

### 3.7 类型与声明的顺序
`type X = struct { … }` 在解析文件前**预登记**，所以同一文件里类型可以先用后写
（`fn f(t: *Timer)` 可以写在 `type Timer` 之前），结构体字段也允许 `*自身名`（链表节点）。
实现是 `mod_load()` 里的一次 token 预扫，不是延后填充符号表。

## 4. 调用约定（内部）
参数 x0..x7、返回 x0、被调方保存/恢复 x29/x30；表达式操作数压机器栈（16 字节槽，
保证 SP 始终 16 对齐）。x9/x10 是编译器 scratch，任何跨语句活跃值不放；x11..x28 由
生成器按需用但都在自己帧内。这不必与任何外部 ABI 一致（没有互操作对象），
只有 Windows 目标要求参数寄存器与 Microsoft ARM64 调用约定同形（x0..x3 + 栈），
恰好满足。

## 5. 语义

* **求值顺序**：从左到右。`a[i] = expr` 先算 `a[i]` 的地址，再算 `expr`；
  复合赋值 `x[i] += 1` 只求值一次下标表达式（不像 `X_BIN(x, 1)` 那样重复求值）。
* `++ / --` 规定为「加/减 1，表达式的值是修改后的新值」，避免前/后置的二义性。
* `for i in lo..hi [by k]`：`hi` 只求值一次，区间为 `[lo, hi)`；`by k` 的 `k` 必须是
  整数字面量（含负数，负数即倒序）。`break` / `continue` 只作用于最内层循环。
* `defer stmt`：只能出现在函数体内，允许「调用语句」或「赋值语句」。
  登记进一个每进程 LIFO 表（`mem.defer_push`，同时记下当前帧基址），
  函数退出时（含 `return` 提前返回）按**后登记先执行**倒序跑完本次调用登记的那些。
  块里的 `defer` 也是**函数退出时**执行，不是块结束。
  返回值在 `return expr` 时就已定下，defer 改局部变量不会影响已定的返回值。
* 除零（**默认检查**）：整数 `/` 与 `%` 的除数为 0 时，编译器在运算前显式判零，
  命中调 `mem.divz("文件:行")` 打印位置并以 **106** 退出。
  这一条是必须的：AArch64 的 `sdiv` 遇零**不陷入**，会静默返回 0 —— 那样
  `7 / 0` 会算成 0 继续跑，属于「结果错了却毫无提示」。
  `--no-div-check` 可关掉（换体积与速度，行为退回硬件语义）。
  其余硬件陷阱（越界写大地址等）仍由所在系统处置：WrenOS 上内核记 SIGSEGV/SIGILL
  并回收；Linux/Android 上表现为 SIGSEGV。
* 越界检查（默认开）：`i < 0 || i >= len` 时调用 `mem.oob_at(i, len, "文件:行")` 打印
  「文件:行: 下标越界：索引 X 超出长度 Y」并以 102 退出。`--no-bounds` 关掉。
* 空指针检查（**默认开**，`--no-nil-check` 关）：解引用 `*p` 前判 0，
  命中调 `mem.nul_at("文件:行")` 打印位置并退出 103。
  默认打开的理由：关掉时解引用空指针就是 SIGSEGV，用户只看到一个
  「Segmentation fault」，既不知道哪一行，也不知道是什么错。
* `assert(cond)`：失败打印「断言失败 <文件>:<行>」并退出 101。
* 整数溢出按硬件回绕，不 trap（要 trap 请自己判）。

## 6. 内建函数（编译器直接生成指令）

| 名字 | 结果类型 | 说明 |
|---|---|---|
| `sizeof(T)` | int | 编译期常量 |
| `addr_of(x)` | `*T` | 取左值地址 |
| `sys_raw(号, a0..a5)` | int | **裸系统调用**；号必须是编译期常量（数字或 `let` 常量）。各目标的寄存器约定由编译器翻译，见 ABI.md |
| `cast(T, x)` | T | 显式转换 |
| `alloc(T)` / `alloc(T, n)` | `*T` | 从语言堆分配（清零） |
| `slice(T, n)` | `[]T` | 分配带头结构的切片 |
| `len(x)` | int | `str` / 切片 / 定长数组 |
| `ptr_add(p, n)` | 同 p | 指针加元素个数 |
| `memcpy(dst, src, n)` | int | 调编译器自带的 `__memcpy` 支持例程 |
| `assert(c)` `trap()` | void | 断言 / `brk` 指令陷入 |
| `heap_base()` `heap_size()` | `*byte` / int | 语言堆那块静态区（`mem` 模块就靠它） |
| `os_kind()` `os_name()` | int / str | 当前目标的稳定编号与名字 |
| `raw_argc()` `raw_argv()` `raw_envp()` | int / `*void` | 入口从内核手里接过的参数向量（WrenOS 恒 0） |
| `ling_deps()` | str | 链入的模块清单：名字 @ 包版本 # 源内容哈希（同一张表烘进产物） |
| `ling_version()` | str | 语言/运行时版本串 |
| `call_import("Name", args…)` | int | 仅 `windows`：经 PE 导入表跳板调用 kernel32 |

## 7. 标准库（全部用翎写成）

系统后端有**契约**：`rt/INTERFACE.txt` 列出每个 `rt/<系统>/sys.ling` 必须提供的函数与参数个数，
`tools/api_check.py` 逐个校验（已接进 `tests/run.sh`）。上层库因此可以只写一份代码。

* `sys`（每系统一份，`rt/<系统>/sys.ling`）：`write(fd,buf,n)`、`write_str(s)`、`exit(code)`、
  `getpid()`、`read_file(path,buf,n)`、`uptime_ms()`、`sysname()`、`spawn/fork/wait/kill/
  signal/sigreturn`（WrenOS 有，其它系统按各自 ABI 明确标注支持与否）。
* `mem`：bump + 首次适配空闲链表的分配器（`alloc/free/realloc/zero/stats`）+
  `oob/nul` 诊断出口 + `defer_base/defer_push/defer_run` 支撑 defer。
* `str`：`make/at/from_bytes/eq/ne/starts/concat/cat3/num/hex/pad/repeat/index_of/slice/to_int`。
* `io`：`print/println`（`int`/`str`/`bool`/`*void` 重载）、`put/nl/sp/print2/print3`、
  `fail/exit/slurp/os/is_wrenos`。
* `list`：`new/push/pop/get/set/len/clear/from_ints` 的可变长 `int` 列表（自动扩容并回收）。
* `sort`：快排 + 小区间插入排序，比较器是函数指针（`cmp_int/cmp_desc/cmp_mod10`）。
* `fmt`：`kv/pad/line/join_nums/hexline`。

## 8. 包（本地库与外部库）

一个包就是一个目录，**不需要 registry/lockfile/网络**：

```
<pkg>/pkg.info        name = textkit
                      version = 0.3.1
                      summary = 一句话
<pkg>/main.ling       import "textkit"      → 这个文件
<pkg>/csv.ling        import "textkit.csv"  → 这个文件
```

搜索顺序：`-I` → `LINGPATH` → `./libs` → `./pkgs` → `~/.ling/lib` → `rt/<目标>/` → `rt/common/` → 源文件目录。
`import "a.b.c"` 里的点就是目录分隔符，逐段回落（`a/b/c.ling` 或 `a/b/c/main.ling`）。

* 模块名与函数名同级：`import "textkit.csv"` 之后写 `textkit.csv.fields(...)`。
* 找不到 `pkg.info` 时版本记 `unversioned`（标准库目录记 `stdlib`）—— **不猜版本号**。
* 每个模块的「名字@版本#源内容 FNV-1a 哈希」会写进产物的只读段，`ling_deps()` 读得到，
  `ling deps x.ling` 编译期也打同一张表。半年后只剩一个二进制也能还原它是谁编的。

## 9. 命令行

```
lingc [-t 目标] [-o 输出] [--heap=N] [--no-bounds] [--nil-check] [-I 目录]
      [-v] [--run] [--targets] [--dump-enc] [--version] 文件.ling
```

* `-t wrenos|linux|android|freebsd|darwin|windows`（默认 `wrenos`）
* `--heap=N` 语言堆字节数：默认 wrenos 16 KiB、其它 256 KiB
* `-v` 打印每个函数的栈帧大小、引用分析结果（保留/剔除多少函数）与符号表（PC → 函数名）
* `--run` 编译完立即执行（只有 `-t linux/android` 有意义）
* `--dump-enc` 输出机器码编码表给 `tools/enc_check.py` 用

## 10. 与「不基于其他语言」这条要求的关系

* 编译器的**实现语言**是 C —— 这是系统底层的通用语，属于你允许的例外；
  它不链接任何 libc：只用 `stdio/stdlib/string` 读写文件与打印错误。
* 产出物**不经过**任何外部汇编器、链接器、libc：指令字由 `src/lingc.c` 里那组编码器函数
  逐条生成，可执行文件的字节由同文件的 ELF/Mach-O/PE 写出器逐字节写出。
* 运行时库是翎写的（`rt/**/*.ling`），编译器在生成用户代码之前把它们一起编进来。
* 自检：`tools/enc_check.py` 拿 GNU as 当裁判核对每一条编码；`tools/bin_check.py`
  按规范解析自己写出的 ELF/Mach-O/PE。