# 翎 · 使用教程

面向"想今天就把手头脚本换成翎"的人。每一节的代码都是**跑过的**：
`examples/tour.ling` 把本文 1–10 课的片段串成一个程序，`ling run examples/tour.ling`
就能看到本文所有输出；`tests/run.sh` 会把每个示例在 6 个目标上编译并校验产物结构。

三条理念贯穿全篇，遇到取舍时按它们排序：

| | 含义 | 在语言里的样子 |
|---|---|---|
| **简便** | 少概念、少仪式、少配置 | 无头文件、无 `#include`、无构建脚本也能编一个文件；库就是一个目录 |
| **高效** | 编译快、跑得快、体积小 | 直出机器码不经过汇编器；切片/结构体按字操作；`--no-bounds` 一行关掉检查 |
| **持久** | 数据、二进制、代码都活得久 | 字符串带长度也带 NUL；依赖指纹烘进产物；包带版本号；出错说人话 |

---

## 0. 装好它

```sh
sh scripts/build.sh            # 编 lingc（会用 GNU as 逐位核对机器码编码器）
sh scripts/install.sh          # 把 lingc / ling 装到 /usr/local/bin
ling run examples/hello.ling   # 本机（Android/Linux）直接跑
ling list                      # 看有哪些包可用
```

`ling` 有六个动词，覆盖 90% 的日常：`run / build / wren / deps / install / test`。
手机共享存储不带执行位，所以 `ling` 会自动找一个能执行的构建目录
（`scripts/lingc_path.sh`，判定办法是真跑一次 `--version`，不信权限位）。

六个目标：`wrenos`（你的自研内核）、`linux`、`android`、`freebsd`、`darwin`、`windows`。
`lingc --targets` 列出来，`lingc -t wrenos x.ling` 编给谁就在文件名里带谁。

## 1. 变量与类型

```
let answer = 42          # 推断为 int，之后不能再赋值
var tries = 0            # 可变
var flag = true          # bool 是独立类型
var initial = 'L'        # 字符字面量 = 一个字节（76）
var name: str = "翎"     # str 不可变
var size: int = sizeof(int)       # 结构体也一样：type Book = struct{…} 之后 sizeof(Book) 就能用
```

* 类型只有 7 类：`int`(64) `bool` `byte` `str` `void`、`*T`、`[N]T` / `[]T`、`struct`。
* **一切值都是一个 64 位字**。`str` 和切片是"指向带头结构区的指针"，
  `struct`/定长数组是"地址即值"。这一条让 ABI 和代码生成都简单。
* 没有隐式 `int → bool`：`if n { }` 编译失败，必须 `if n != 0 { }`。这是刻意的 ——
  把"我在判空还是判零"这种歧义留在编译期。
* 转换只有 `cast(T, x)`：`cast(byte, 300)` 截断、`cast(int, p)` 取地址、
  `cast(*Foo, p)` 换指针类型。**没有隐式窄化**。
* 中文标识符是一等公民：`fn 双(x: int) -> int { return x * 2 }` 合法。

## 2. 控制流

```
if n < 0 { io.println("负") } elif n == 0 { io.println("零") } else { io.println("正") }

while i < s.len { i += 1 }

for i in 0..10 { }             # 半开区间 [0,10)
for i in 0..100 by 7 { }       # 步长必须是字面量，可以是负数
for i in 0..10 { if i == 3 { break } }
```

* `..` 是**半开**区间，上界只求值一次（写 `for i in 0..costly()` 不会每次都调）。
* `break` / `continue` 只作用于最内层循环。
* 换行没有分号语义：**行首的 `-`/`+` 会被当成新的一元运算**。跨行长表达式请用括号包住。

## 3. 函数

```
fn add(a: int, b: int) -> int { return a + b }
fn show(s: str) { io.println(s) }        # 无 -> 就是 void
fn 双(x: int) -> int { return x * 2 }
fn 双(s: str) -> str { return s + s }    # 重载：按实参类型分派
fn 二倍(x: int) -> int { return 双(x) }   # 想要某一版重载的地址，就包一层不重名的
var f: *void = 二倍                       # 函数名当值 = 地址（fnptr）
io.println(f(100))                        # 间接调用，返回按 int 看
```

* 递归直接写，没有深度限制，**但 WrenOS 的用户栈只有 4 KB**：
  递归深、局部数组大的函数在 WrenOS 上要收着（编译器对栈帧 > 3200 字节给警告，
  `lingc -v` 打印每个函数的栈帧大小）。
* **取重载的地址必须给不重名的包装**：`var f = 双` 说不清要哪一版，翎不猜（`双_int` 那种
  合成名字也不存在 —— 老老实实写 `fn 二倍(x: int) -> int { return 双(x) }`）。
* 最多 8 个形参（x0–x7），超出编译期报错，而不是悄悄踩栈。
* 翎**没有闭包**：函数指针就是地址，不捕获环境。要状态就显式传结构体指针。

### 方法式调用（UFCS）

翎没有"成员函数"，但有统一函数调用：**`x.f(a)` 在没有字段 `f` 时，去 `x` 的类型所属模块找 `f(x, a)`**。

```
var b = bytes.new(16)
b.put('h')                 # 等价 bytes.put(b, 'h')
b.put_str("ello")
io.println(b.at(0))        # 等价 bytes.at(b, 0)
io.println(b.len())        # 等价 bytes.len(b)
```

规则说得死：归属模块 = 结构体**定义在哪个模块**（`type Buf` 在 `bytes` 里，所以 `b.put` 找 `bytes.put`）；
`str` 的归属是 `str`；字段优先于方法；模块名打头（`io.println`）永远走限定调用。
这样既拿到 `x.f()` 的手感，又不用把函数真的塞进类型里 —— 类型是数据布局，不是命名空间。

## 4. 字符串与切片

```
var s = "翎 language"
io.println(s.len)              # 12：是字节数，不是字符数
io.println(str.slice(s, 0, 3)) # 一个中文字（UTF-8 占 3 字节）
io.println(str.upper("hi"))    # HI
io.println(str.trim("  x  "))  # x
io.println(str.num(2026))      # "2026"
io.println(str.hex(0xDEADBEEF))
io.println("a" + "b")          # 拼接：str.concat，长度自带
var xs = slice(int, 8)         # 堆上切片：xs.len / xs.cap / xs.data
for i in 0..xs.len { xs[i] = i * i }
```

* **翎只把字符串当"一串字节"**，不做 Unicode 语义切分。`s.len` 是字节数、`s[i]` 是字节。
  这条选择换来的是：没有两种"长度"、没有隐藏分配、跨系统行为一致。
  **要按字符干活就用 `utf8` 库**（下面就是），它把"字符视角"做成显式的一层：

```
import "utf8"
var zh = "你好，翎！abc"
io.println(zh.len)                 # 18：字节数
io.println(utf8.chars(zh))         # 8：字符数（码点）
io.println(utf8.width(zh))         # 13：终端显示宽度（汉字算 2 列）
io.println(utf8.first(zh, 3))      # 你好，   ← 按字符切，不会劈开汉字
io.println(utf8.char_slice(zh, 2, 5))  # ，翎！
io.println(utf8.nth(zh, 0))        # 你
io.println(utf8.char_at(zh, 1))    # 22909（U+597D 好）
io.println(utf8.chr(0x7FBD))       # 羽
io.println(utf8.byte_of_char(zh, 3))   # 9：第 4 个字符的字节偏移
io.println(utf8.char_index(zh, 9))     # 3：字节偏移 9 是第 4 个字符
var ws = utf8.words(" 你好　世界 ling ")   # 按空白切（认全角空格 U+3000）
io.println(utf8.word_at(ws, 1))    # 世界
io.println(utf8.pad_width("中文", 8) + "|")  # 中文    |  ← 终端表格对齐靠它
```

* `utf8` 的越界一律钳到边界（不 panic）：`char_slice(s, -3, 999)` 就是整个串，
  `nth(s, 999)` 是空串，`char_at(s, 999)` 是 -1。文本处理里越界太常见，
  不该让调用方每次都先判边界。
* 对齐中文表格**必须**用 `utf8.pad_width`，不能用 `str.pad`：后者按字节补，
  汉字一补就歪。这是中文优先的语言里最容易踩的一个坑。
* 内存布局 `{len, 字节..., 0}` —— **既带长度又带 NUL**：
  Linux/FreeBSD/Darwin 用 `(buf, len)` 走 `write`，WrenOS 的 `SYS_WRITE` 只认 C 串就直接给 `.data`。
  一份布局伺候两种 ABI，这就是"持久"的具体形状：写出的东西不会因目标系统而变。
* 要**构造**文本请用 `bytes`（`bytes.new` → `put/put_str/put_le32/put_num` → `to_str`）：
  它按 2 倍扩容，不会像反复 `a + b` 那样产生一串中间字符串。

## 5. 结构体、数组、切片

```
type Book = struct { title: str, pages: int, done: bool }

fn 读完(b: Book) { b.done = true }     # 形参是聚合类型 ⇒ 引用，改的就是调用方那个

var bk: Book
bk.title = "将进酒"  bk.pages = 128  bk.done = false
读完(bk)
io.println(bk.done)      # true

var shelf = slice(Book, 2)
shelf[0].pages = 10      # 切片元素是结构体也照常按字段访问
```

* **聚合类型的值就是它的地址**：`x.f` 对结构体变量和结构体指针写法一致，编译器按类型决定要不要解引用。
* 聚合类型作形参是**传引用**（不复制）；聚合类型之间赋值是**整体拷贝**（编译器自带 `__memcpy`）。
* 聚合类型不能当返回值 —— 返回 `*Book`。
* `[N]T` 定长数组在栈上（WrenOS 4 KB 栈请慎用大数组）；`[]T` 切片在语言堆上，带 `len/cap`。
* 没有结构体字面量（`Book{...}` 不行），写 `alloc(Book)` 再逐字段赋值，或者自己写个 `new_book(...)`。

## 6. 库：标准库与内建

自动装载（不用 import 也能用，但**建议写上**，读代码的人一眼看见）：`sys mem str io`。
其余按需 `import`：

```
import "math"     # abs sign min max clamp pow gcd lcm floordiv mod isqrt is_prime count_primes ewma
import "bytes"    # 可变字节缓冲：new put put_str put_num put_le32 at len clear to_str free reserve
import "path"     # 纯字符串路径：join basename dirname ext stem norm is_abs sep
import "list"     # 64 位字的可变长列表：new push pop get set len clear from_ints
import "map"      # 整数哈希表（开放寻址+自动扩容）：new put get get_or has len key_at val_at
import "sort"     # 快排+小区间插入：sort(l, cmp)，cmp 是函数指针
import "rand"     # xorshift64*：new next below shuffle（可复现）
import "json"     # 值树 + parse + dump + find/dig
import "time"     # uptime_ms sleep_ms hms timer/start/stop/elapsed
import "args"     # 命令行：count at get user_count flag value_of join dump
import "env"      # 环境变量：get has count at
import "fs"       # 文件：read read_str write_str append_str write_line exists open close log_*
import "fmt"      # kv pad line join_nums hexline
import "test"     # 单测框架：section ok eq_int eq_str done
```

**内建函数只有 16 个**（`sizeof addr_of sys_raw heap_base heap_size cast alloc slice len
ptr_add memcpy call_import os_kind os_name raw_argc raw_argv raw_envp ling_deps ling_version`），
其余全是翎自己写的库 —— 想读哪个库的实现，直接打开 `rt/common/<名字>.ling`，没有二进制黑盒。

内建名是保留字。模块里如果定义了同名函数（`mem.alloc` 的短名 `alloc`），
本模块内部调用要写限定名 `mem.alloc(...)`，否则会被内建抢走。

## 7. 集合与算法

```
var words = map.new(8)
map.put(words, str.hash("ab"), 1)
map.put(words, str.hash("ab"), map.get(words, str.hash("ab")) + 1)

var l = list.new(4)
for k in 0..10 { list.push(l, math.abs(9 - 2 * k)) }
sort.sort(l, sort.cmp_int)             # 换 sort.cmp_desc / sort.cmp_mod10 就换序
```

* `list` / `map` 存的都是 64 位字：放 `int` 直接放，放对象放 `cast(int, 指针)`，取回 `cast(*Book, v)`。
* `map` 的键必须是 `int`（字符串自己 `str.hash`）；值同理。这是"没有泛型"换来的简洁，
  代价是要显式 `cast` —— 但一次 `cast` 比一套类型参数的编译期代价低得多。
* 分配器：bump + 首次适配空闲链表 + 大块分裂；`free` 不做相邻合并（ROADMAP 里写着）。
  长跑前先看 `mem.stats()`，需要更大堆就 `--heap=N`。

## 8. JSON（没有泛型也能表达树）

```
var root = json.jobj()
json.set(root, "名字", json.jstr("翎"))
json.set(root, "页数", json.jnum(128))
var tags = json.jarr(); json.push(tags, json.jstr("os")); json.push(tags, json.jbool(true))
json.set(root, "tags", tags)
io.println(json.dump(root))            # {"名字":"翎","页数":128,"tags":["os",true]}
var back = json.parse(json.dump(root))
io.println(json.dig(back, "页数").num) # 128
```

节点是"类型标签 + 三格"的结构体，子节点存进 `list`。**没有枚举、没有泛型、没有虚表**，
一样能把树讲清楚 —— 这是"简便"的一种：与其加一套语言机制，不如用已有的机制表达。

## 8.5 从键盘读输入（做游戏/问答必备）

三个函数，都在 `io` 里：

```ling
> io

= main() int
  @ 名字 str = io.ask("你叫什么？")     # 提示 + 读一行
  ! io.println("你好，" + 名字)

  @ 岁数 int = io.ask_int("多大了？", 0)  # 读一行当整数，不是数字就给 0
  ! io.println("明年你就 " + str.num(岁数 + 1) + " 岁")

  @ 下一行 str = io.read_line()          # 只要一行，不要提示
  ^ 0
```

- `io.read_line()` → 读一行，**不含换行符**。
- `io.ask(提示)` → 先打印提示，再读一行。
- `io.ask_int(提示, 兜底值)` → 读一行并转成整数；输入不是数字就返回兜底值（不会崩）。

**怎么判断「用户敲完了」（EOF）**：`read_line` 返回**空串**（长度 0）。所以循环要写成：

```ling
> io

= main() int
  ~ true
    @ 行 str = io.read_line()
    ? io.eof()
      ~ (跳出)                 # 没有更多输入了，退出循环
    ! io.println("收到：" + 行)
  ^ 0
```

> 注意：`str` 是值类型，返回不了 `null` —— 所以这里用「空串」表示输入结束，
> 不是 `null`。写 `? 行 == null` 编译不过，编译器会告诉你类型不符。

**完整例子（猜数字，App 里 `samples/08-猜数字.ling`）**：

```ling
> io
> rand
> time

= main() int
  ! io.println("我想好了一个 1~100 的数，你猜猜看")
  @ 随机 *rand.Rng = rand.new(time.now_ms())
  @ 答案 int = rand.below(随机, 100) + 1
  @ 次数 int = 0

  ~ true
    @ 猜 int = io.ask_int("第 " + str.num(次数 + 1) + " 猜：", -1)
    ? 猜 == -1
      ! io.println("没收到输入，先退出")
      ~ (跳出)
    $ 次数 = 次数 + 1
    ? 猜 < 答案
      ! io.println("小了")
    \ 猜 > 答案
      ! io.println("大了")
    \
      ! io.println("猜对了！你用了 " + str.num(次数) + " 次")
      ~ (跳出)
  ^ 0
```

**在 IDE 里跑**：程序一调 `read_line`，下面就会冒出**输入框** —— 敲一行按回车（或点「发送」）
就送进程序。想中断点「停止」。

**在终端里跑**（`lingc --run` 或直接执行产物）：就是普通的 stdin 管道：

```sh
printf '50\n75\n97\n' | ./你的程序
```

**在 WrenOS 上**：目前还没有键盘/串口输入，`read_line` 一律返回空串（等于「输入结束」），
循环会干净退出而不是卡死。

## 8.6 界面：从「画一次」到「状态重绘」

`ui` 模块的思路：**界面是状态的一个函数**。把画法写成一个普通函数，
`ui.重绘` 每次喂它一个状态，就整树重画一遍 —— 不引入第二种布局语言：

```ling
> ui
> str

= 画(w int, 计数 int)
  ! ui.行(w)
  ! ui.卡片(w, "计数器")
  ! ui.文本(w, "当前：" + str.num(计数))
  ? 计数 > 0
    ! ui.状态(w, "有内容")
  \
    ! ui.状态(w, "空")
  ! ui.布局结束(w)

= main() int
  @ w int = ui.app("状态重绘")
  ! ui.极简(w)
  ! ui.重绘(w, 0, 画)     # 第 0 版：空
  ! ui.重绘(w, 1, 画)     # 第 1 版：有内容
  ! ui.关闭(w)
  ^ 0
```

三条约定：

* `画法` 就是普通函数 `fn(win: int, 状态: int)` —— 界面模块里的任何函数都能当画法。
* 每次重绘先发一行 `@@LING:重绘:<窗口号>:<状态号>@@`，宿主据此知道是第几版界面，
  丢弃旧内容还是做转场由宿主决定，协议不替它决定。
* 状态是 64 位字：整数直接传，复杂状态传 `cast(int, 指针)` —— 界面层只管
  「状态进、界面出」，不规定你的状态长什么样。

跑起来看到的是一串宿主协议（终端也能直接读）；手机 IDE 或以后的 WrenOS 桌面
解析同一套协议，渲染成真窗口。事件驱动（定时刷新、输入触发）用 `event` 的回调
调 `ui.重绘` 即可，不需要第二套机制。

## 9. 系统能力矩阵（该说的都说死）

| 能力 | wrenos | linux | android | freebsd | darwin | windows |
|---|---|---|---|---|---|---|
| `io.print` 输出 | ✅ SYS_WRITE（自动切 ≤127 字块） | ✅ | ✅ | ✅ | ✅ | ✅ WriteFile |
| `io.read_line/ask` 读输入 | ❌ 恒「输入结束」（还没接键盘） | ✅ | ✅ | ✅ | ✅ | ✅ ReadFile |
| `args.*` 命令行 | ❌ 恒 0（EL0 没有参数向量） | ✅ | ✅ | ✅ | ✅ | ✅ |
| `env.*` 环境变量 | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ |
| `fs.read` 读文件 | ✅ 只读 RAMFS | ✅ | ✅ | ✅ | ✅ | ❌（待接 CreateFileW） |
| `fs.write/append` | ❌ 内核没给写调用 | ✅ | ✅ | ✅ | ✅ | ❌ |
| `time.uptime_ms` | ❌ −1 | ✅ | ✅ | ✅ | ✅(gettimeofday) | ❌ |
| `time.sleep_ms` | ❌ | ⚠️ 见下 | ⚠️ 见下 | ✅ | ✅ | ❌ |
| `sys.fork/spawn/wait` | ✅ | ❌（aarch64 只有 clone） | ❌ | ❌ | ❌ | ❌ |

`sleep_ms` 走 `nanosleep(2)`：在**本机的 PRoot 沙箱里**它返回 -14（PRoot 不转发这个调用，
同一个指针喂给 `clock_gettime` 是好的 —— 所以这是环境限制，不是号表错）。原生 shell 下没实测，
所以这里标 ⚠️ 而不是 ✅。

不支持的接口**返回 -1 并写明原因**，不返回 0 让你以为成功 —— 见 `rt/<系统>/sys.ling` 里的
`fn unsupported() -> int { return -1 }`。

## 10. defer 与资源

```
var dtrace = ""

fn 关资源() {
    defer dtrace = dtrace + "释放B "
    {
        defer dtrace = dtrace + "释放A "
        dtrace = dtrace + "干活 "
    }
}
# 输出：干活 释放A 释放B
```

* 登记后进栈，**函数退出时倒序结算**；块里的 `defer` 也是函数退出时跑（不是块结束）。
* `return expr` 先把值存进结果槽再跑 defer，所以 defer 改局部变量**不会**改已定的返回值。
* 递归安全：每次调用记住自己的基址（`mem.defer_base()`），只结算自己登记的。
* 目前 `defer` 只接受"调用"或"赋值"两种语句。

## 11. 出错时它会说什么

| 情况 | 行为 | 退出码 |
|---|---|---|
| 下标越界（默认开检查） | `下标越界：索引 9 超出长度 4` | 102 |
| 语言堆不够 | `语言堆不够：需要 N 字节，总共 M 字节（--heap=N 可调）` | 105 |
| `assert` 失败 | `panic: 断言失败 <模块>:<行>` | 101 |
| `mem.nul()`（`--nil-check` 时） | `空指针解引用` | 103 |
| defer 表满 | `defer 栈溢出` | 104 |
| 除零 / 真非法指令 | 交给所在系统的异常路径（WrenOS 内核会记 SIGILL/SIGSEGV 并只杀这个任务） | — |

`--no-bounds` 关掉越界检查（体积更小、更快）；`--nil-check` 打开空指针检查。
两者都是编译期开关，不是运行期选项 —— 翎不在用户态偷偷插指令。

## 12. 写自己的包（本地库 / 外部库）

一个包就是一个目录，**不需要 registry、不需要 lockfile、不需要联网**：

```
pkgs/textkit/
├── pkg.info          name = textkit
│                     version = 0.3.1
│                     summary = 翎的文本小工具包
├── main.ling         import "textkit" 就是它
└── csv.ling          import "textkit.csv"
```

```
import "textkit"
import "textkit.csv"

io.println(textkit.slug("  Hello 翎 World -- Again  "))   # hello-world-again
var fs = textkit.csv.fields("a,bb,,d", 44)                 # 空字段也在
```

搜索顺序：`-I` → `LINGPATH` → `./libs` → `./pkgs` → `~/.ling/lib` → `rt/<系统>` → `rt/common` → 源文件目录。

```sh
ling deps  x.ling          # 解析到的模块 + 包版本 + 源内容指纹
ling install ./pkgs/textkit # 复制到 ~/.ling/lib，别的项目就能 import
ling list                  # 各处能发现的包
```

`ling deps` 的输出（真实的一次解析）：

```
io        stdlib     7aff176c7680a699
textkit   0.3.1      5fae186d9996bad9
csv       …
main      app        76eb0e5986954b4c
```

同一份指纹会**烘进可执行文件**，运行期用 `ling_deps()` 就能读到：
半年后拿到一个孤零零的翎二进制，也能知道它是用哪个版本的哪些代码编出来的。
这就是"持久"—— 不给外部 lockfile，也不指望你留着源码目录。

外部包想更硬一点还可以走内容哈希：`pkg.info` 不写版本时记 `unversioned`，
**翎不猜版本号**（标准库目录记 `stdlib`）。

## 13. 上 WrenOS

```sh
ling wren  examples/tour.ling       # 复制一份 WrenOS 源码树 → 注入开机表 → build → QEMU → 抓串口
ling cross tests/suite.ling         # 同一份源码，WrenOS vs Linux 输出逐字比对
ling cross examples/tour.ling       # 任何程序都可以比：程序自己打两个哨兵 @@LING-BEGIN/END@@
```

要做逐字比对，程序得**系统无关**：不要打印 pid、时钟、地址这类值
（那些放在 `examples/clock.ling`），并在开头/结尾各打一个哨兵
`io.println("@@LING-BEGIN@@")` / `io.println("@@LING-END@@")` —— 内核日志和别的任务的
输出就不会混进比对范围。`tests/suite.ling`、`examples/tour.ling` 都这么写着。

它不会碰你的主源码树（副本在项目内 `.harness/wrenos`）。WrenOS 侧的硬约束在 `docs/ABI.md`，
日常只记三条：**映像 ≤ 64 页**（超了编译期就报，`--heap` 调小）、
**用户栈 4 KB**（大局部数组改用堆上切片）、**一次 `SYS_WRITE` ≤ 127 字节**（运行时已替你分块）。

## 14. 性能与体积的实话

* 没有优化pass：表达式走栈、常量走 `movabs`，正确性换性能的债还没还（ROADMAP）。
* 编译器跑两趟做**引用剔除**：第一趟静默记引用、第二趟只生成被引用到的函数
  （`hello` 的 text 19992 → 9600）。所以 `import` 多几个模块不再可怕，但**保守**：
  被一个本身已死的函数引用到仍会保留。`lingc -v` 会打「保留 N / 剔除 M」，
  `--no-dce` 可退回全量（两者输出逐字相同，回归里比着）。
* 想要快：`--no-bounds`、用切片代替 `map`（`map` 一次哈希三个乘法）、
  用 `bytes` 拼字符串（`a + b` 每次一个新对象）。
* `lingc -v` 打印每个函数的栈帧大小与符号表（PC → 函数名，崩了能对上号）。

## 15. 单元测试

```
import "io"
import "test"
import "math"
import "map"
import "textkit"

fn main() -> int {
    test.section("textkit")
    test.eq_str(textkit.slug(" A B "), "a-b", "去空白与折叠")
    test.eq_int(math.gcd(48, 18), 6, "gcd")
    var m = map.new(4)
    map.put(m, 3, 30)
    test.ok(map.has(m, 3), "键存在")
    test.eq_int(map.get(m, 3), 30, "值对得上")
    return test.done()        # 失败数当退出码
}
```

跑法与本文所有输出一样进 CI 化脚本：`sh tests/run.sh`（6 目标编译 + 容器结构校验 + 输出逐字比对）、
`sh tests/cli.sh`（故意失败路径的诊断文本与退出码）。

## 16. 十个坑（都在真实调试里踩过）

1. `if n { }` 不过 —— 要 `if n != 0 { }`。
2. 行首的 `-`：上一行的表达式会跟它连起来算减法。跨行用括号。
3. `x++` 的值是**自增后**的新值（没有前/后置之分）。
4. 结构体不能从函数返回，返回 `*T`；聚合形参是引用，改了就是改了调用方的。
5. `s.len` 是字节数；中文一个字是 3 字节。
6. 比较两个 `str` 的**地址**要 `cast(int, a) == cast(int, b)`；`==` 在字符串上是内容比较（走 `str.eq`）。
   在 `str.eq` 自己内部写 `a == b` 会自我无限递归 —— 库代码里就踩过这个。
7. 内建名（`alloc`/`slice`/`len`…）会抢走同名的裸函数调用；调自己的要用限定名 `mem.alloc(...)`。
8. `cast(T, x)` 是指定位转换，`byte` 只保住低 8 位（读也按 8 位读）。
9. `for i in 0..n by k` 的 `k` 必须是字面量（大步长编译器会自己走寄存器，不会被截断）。
10. **函数不捕获环境**：比较器/回调要的状态必须是全局或参数，且在调用**之前**赋值
    （`examples/wordfreq.ling` 第一版就把 `g_counts = counts` 写在 `sort` 后面，直接段错误）。
11. 类型不能靠隐式转换变宽；跨模块同名结构体只有一份命名空间，起名字要谨慎（`list.List` 是唯一的那个 `List`）。

## 17. 速查

```
程序  fn main() -> int { return 0 }        库  module = 文件名，成员用 mod.name 访问
声明  let x = 1  /  var x: int = 1         类型  int bool byte str void *T [N]T []T struct
函数  fn f(a: int) -> int { … }            重载  按参数类型/个数，模块限定名优先
切片  var s = slice(int, n)  s.len s.cap s.data
分配  alloc(int, 16)  alloc(Book)  mem.free(p)      堆  heap_base() heap_size() --heap=N
方法  x.f(a) ⇒ <类型归属模块>.f(x, a)                内建 16 个，见第 6 课
编译  lingc -t wrenos|x -o out in.ling --deps -v --no-bounds --nil-check -I dir
跑    ling run x.ling | ling wren x.ling | ling cross x.ling | ling test
```

Further reading：语言规则看 [SPEC.md](SPEC.md)，系统适配细节看 [ABI.md](ABI.md)，
没做的事看 [ROADMAP.md](ROADMAP.md)。