# 翎 · 标准库 API 手册

> 本手册由 `rt/common/*.ling` 源码自动提取，随编译器版本同步。
> 用法：`> 模块名` 引入后调用 `模块名.函数(参数)`。

共 **28** 个模块。

## 索引

- [`args`](#args) — 命令行参数
- [`bytes`](#bytes) — 可变字节缓冲
- [`dyn`](#dyn) — 动态容器（Vec/Text）
- [`env`](#env) — 环境变量
- [`errno`](#errno) — 错误码到文本（Linux errno 表 + 常用常量）
- [`event`](#event) — 动态事件队列（周期/取消）
- [`fmt`](#fmt) — 格式化
- [`fs`](#fs) — 文件系统
- [`glob`](#glob) — 通配符匹配（* ? [abc] [a-z] [!abc]）
- [`gui`](#gui) — 宿主界面协议
- [`input_event`](#input_event) — 输入事件源
- [`io`](#io) — 输入输出
- [`json`](#json) — JSON 解析与生成
- [`list`](#list) — 动态数组
- [`map`](#map) — 哈希表
- [`math`](#math) — 数学
- [`mem`](#mem) — 内存池
- [`os`](#os) — 操作系统信息
- [`path`](#path) — 路径处理
- [`rand`](#rand) — 随机数
- [`sort`](#sort) — 排序
- [`str`](#str) — 字符串（不可变，带长度）
- [`test`](#test) — 测试辅助
- [`time`](#time) — 时间
- [`tty`](#tty) — 终端控制（光标/清屏/样式/256 色/真彩/标题/响铃）
- [`ui`](#ui) — 声明式界面层（主题/布局原语/属性）
- [`utf8`](#utf8) — UTF-8 文本处理（中文）
- [`手机`](#手机) — 手机能力（吐司/通知/震动/复制，输出 @@LING 指令由宿主执行）

---

## args

*命令行参数*

> 翎 · 命令行参数 参数向量是内核压在入口栈上的，_start 已经把它接进来了（见 gen_start）。 WrenOS 的 EL0 现在没有参数向量，那里 raw_argc() 就是 0 —— 库不撒谎。

```ling
args.count() -> int
args.at(i: int) -> str
args.argv0() -> str
args.has_args() -> bool
args.get(n: int) -> str
    # 第 n 个「用户参数」（跳过程序名）
args.user_count() -> int
args.flag(name: str) -> bool
args.value_of(name: str) -> str
args.join(start: int) -> str
args.dump()
```

---

## bytes

*可变字节缓冲*

> 翎 · 可变字节缓冲 —— 拼协议包、攒文本都靠它，扩容按 2 倍走

```ling
bytes.new(cap: int) -> *Buf
bytes.reserve(b: *Buf, extra: int)
bytes.put(b: *Buf, v: int)
bytes.put_str(b: *Buf, s: str)
bytes.put_num(b: *Buf, v: int)
bytes.put_le32(b: *Buf, v: int)
bytes.at(b: *Buf, i: int) -> int
bytes.len(b: *Buf) -> int
bytes.clear(b: *Buf)
bytes.to_str(b: *Buf) -> str
bytes.free(b: *Buf)
```

---

## dyn

*动态容器（Vec/Text）*

> 翎运行时 · 动态容器 这里的“动态”是运行时动态：容量按需增长，数据可以在程序运行中创建、 修改、追加、弹出。元素统一为 64 位字，int 与指针都能放进去。

```ling
dyn.vec(cap: int) -> *Vec
dyn.grow(v: *Vec)
dyn.push(v: *Vec, x: int)
dyn.pop(v: *Vec) -> int
dyn.get(v: *Vec, i: int) -> int
dyn.set(v: *Vec, i: int, x: int)
dyn.remove(v: *Vec, i: int)
    # 删除一个元素：后面的元素左移，保持顺序。
dyn.len(v: *Vec) -> int
dyn.clear(v: *Vec)
dyn.free(v: *Vec)
dyn.text() -> *Text
dyn.add(t: *Text, s: str)
dyn.add_num(t: *Text, n: int)
dyn.string(t: *Text) -> str
dyn.text_free(t: *Text)
```

---

## env

*环境变量*

> 翎 · 环境变量：envp 是内核给的 "K=V" 串数组，这里只做零拷贝的查找

```ling
env.get(name: str) -> str
env.has(name: str) -> bool
env.count() -> int
env.at(i: int) -> str
```

---

## errno

*错误码到文本（Linux errno 表 + 常用常量）*

> ROADMAP 里点名缺的一块。sys 后端返回的错误一律是「负数 errno」， 上层只看得到 -2、-13 这种数字。这里把它翻成人话。 立场：**不做 i18n 框架**。错误文本只给开发者看，中文写死就够。 真要本地化，那是应用层的事，不该塞进运行时。

```ling
errno.of_errno(e: int) -> str
    # Linux/Android 的 errno（正数形式，调用方传负数或正数都收）
errno.describe(e: int) -> str
    # 带编号的完整形式，日志里好用
errno.is_err(v: int) -> bool
    # 判断一个返回值是不是错误（sys 层约定：负数即错）
errno.check(v: int) -> str
    # 把「负数 errno」或「0 表示成功」统一成可读文本
```

---

## event

*动态事件队列（周期/取消）*

> 翎运行时 · 动态事件队列 事件在运行时创建并排队；poll(now) 会按到期时间取出事件，交给回调。 回调签名：fn callback(kind: int, value: int) -> void fnptr 在翎里就是 *void，状态通过 value 或显式结构体指针传入。 event.add       一次性事件，触发后自动删除 event.every     周期事件，返回 id；到点触发后会排下一轮

```ling
event.queue(cap: int) -> *Queue
event.next_id(q: *Queue) -> int
event.less(a: int, b: int) -> int
event.add(q: *Queue, at: int, kind: int, value: int, cb: *void) -> int
event.every(q: *Queue, first_at: int, period_ms: int, kind: int, value: int, cb: *void) -> int
event.add_text(q: *Queue, at: int, kind: int, value: int, text: str, cb: *void) -> int
event.sort_now(q: *Queue)
event.find_at(q: *Queue, id: int) -> int
event.cancel(q: *Queue, id: int) -> bool
event.poll(q: *Queue, now: int) -> int
event.len(q: *Queue) -> int
event.alive(q: *Queue) -> int
event.free(q: *Queue)
```

---

## fmt

*格式化*

```ling
fmt.kv(k: str, v: int) -> str
fmt.pad(s: str, w: int) -> str
fmt.line(n: int) -> str
fmt.join_nums(l: []int, sep: str) -> str
fmt.hexline(v: int) -> str
```

---

## fs

*文件系统*

> 翎 · 文件系统：能做的说能做，不能做的明确说 -1 WrenOS 的 EL0 现在只有 SYS_READ（读 RAMFS），没有写与打开系统调用； 那里 fs.write_* 一律返回 -1，而不是假装成功。

```ling
fs.mode_of(flags: int) -> int
    # Linux/aarch64 的旗标是八进制常量：O_WRONLY=1 O_RDWR=2 O_CREAT=0o100(0x40) O_TRUNC=0o1000(0x200) O_APPEND=0o2000(0x400)。 0x8 是 O_NOCTTY —— 一开始把「追加」写成它，结果每次从文件头覆盖写， surface 测试里那句 size=5 内容=!ello 就是它露出来的。
fs.open(path: str, flags: int) -> int
fs.close(fd: int) -> int
fs.read(path: str, buf: *byte, cap: int) -> int
    # 一次读满 buf；返回读到的字节数或 -1（不自动扩容，保持可预期）
fs.write_bytes(path: str, p: *byte, n: int) -> int
fs.write_str(path: str, s: str) -> int
fs.append_str(path: str, s: str) -> int
fs.write_line(path: str, s: str) -> int
fs.exists(path: str) -> bool
fs.read_str(path: str, buf: *byte, cap: int) -> str
    # 读成 str：先按 chunk 读进 buf，调用方给容量；够用就好，不做二次扩容魔法
fs.log_open(path: str) -> *Log
fs.log_line(l: *Log, msg: str) -> int
```

---

## glob

*通配符匹配（* ? [abc] [a-z] [!abc]）*

> ROADMAP 里点名缺的一块。只做匹配，不做目录遍历（遍历要 fs 递归， 那是另一件事）。编译器工具链最常用的就是「这个文件名符不符合 *.ling」。 语法：`*` 匹配任意字符（不含分隔符）· `?` 匹配单个字符（不含分隔符） `**` 跨目录匹配 · `[abc]` 字符集 · `[a-z]` 范围 · `[!abc]` 取反 立场：**不回溯有限自动机**，用经典的双指针 + 星号回溯，够用且代码短。

```ling
glob.is_sep(c: byte) -> bool
glob.match_seg(pat: str, s: str, from_i: int, from_j: int, cross: bool) -> bool
    # 单段匹配（`*` 不跨 `/`）。sep_stop=true 时不让通配符吃掉分隔符。
glob.match(pat: str, s: str) -> bool
    # 完整匹配：`*` 可以跨 `/`（`**` 是它的显式写法，这里等价）
glob.match_path(pat: str, s: str) -> bool
    # 单段匹配：`*` 不跨 `/`，像 shell 的普通文件名通配
glob.literal_prefix(pat: str) -> int
    # 找第一个「不含通配符」的公共前缀长度，用来做快速排除
glob.is_ling(s: str) -> bool
    # 常量常见模式，省得每次现拼字符串
glob.is_c(s: str) -> bool
glob.is_md(s: str) -> bool
glob.is_expect(s: str) -> bool
glob.match_any(pats: []str, s: str) -> bool
    # 多个模式任一命中
```

---

## gui

*宿主界面协议*

> 翎运行时 · 宿主界面协议 设计目标：写小应用时只需要输出一个名字，宿主就能显示界面。 Ling 侧不直接链接 GUI 库；它输出宿主协议，终端会看到文本， 宿主 App 可以把协议渲染成真正的窗口、卡片、按钮、输入框。 协议格式： @@LING:界面:<窗口号>:<标题>@@

```ling
gui.window(标题: str) -> int
gui.text(win: int, 正文: str)
gui.number(win: int, 值: int)
gui.button(win: int, 按钮文本: str) -> int
gui.input(win: int, 提示文本: str) -> str
gui.refresh(win: int)
gui.clear(win: int)
gui.status(win: int, 状态文本: str)
gui.hint(win: int, 提示文本: str)
gui.close(win: int)
```

---

## input_event

*输入事件源*

> 翎运行时 · 把标准输入包成事件 pump(q, kind, now, limit) 读取最多 limit 行已经到达的标准输入，每行变成 一个协议输出。这里的“事件”是输入事件源，不改变 event 回调签名； 调用者仍可以用 event.add 安排后续时间事件。

```ling
input_event.pump(kind: int, limit: int) -> int
```

---

## io

*输入输出*

> 差异全在 sys 后端里消化：WrenOS 要分块 + NUL 结尾，Linux 直接 write(1,...)。 这一层只负责「把值变成文字」，所以两个系统上看到的行为完全一致。

```ling
io.put(s: str)
io.print(s: str)
io.print(n: int)
io.print(b: bool)
io.print(p: *void)
io.println(s: str)
io.println(n: int)
io.println(b: bool)
io.println(p: *void)
io.println()
io.nl()
io.sp()
io.print2(a: int, b: int)
io.print2(a: str, b: str)
io.print3(a: int, b: int, c: int)
io.fail(msg: str)
    # 断言失败的路径（编译器为 assert() 生成对它的调用）
io.exit(code: int)
io.flush()
io.in_refill() -> bool
    # 把内部缓冲区补满。返回是否还有数据。
io.eof() -> bool
    # 输入是否已经结束（读到 EOF 了）。 read_line 返回空串时，用它区分「用户敲了空行」还是「没有更多输入了」。
io.reset_input()
    # 重置输入状态（比如跑完一段之后想重新读）
io.read_line() -> str
    # 读一行（到 '\n' 为止，返回值不含换行符）。 读到结尾（EOF）返回空串 ""。判断 line.len == 0 就是没有更多输入。 想区分「空行」和「输入结束」，用 io.eof() 查（见下）。 用法： var line = io.read_line()
io.ask(prompt: str) -> str
    # 提示一句再读一行（终端上一行搞定）
io.ask_int(prompt: str, fallback: int) -> int
    # 读一行并当作整数；不是数字时返回 fallback
io.slurp(path: str, buf: *byte, cap: int) -> int
    # 读一个文件的全部文本；失败返回 null。两个系统都走 sys.read_file。
io.os() -> str
io.is_wrenos() -> bool
```

---

## json

*JSON 解析与生成*

> 翎 · JSON：一棵树，节点用「类型 + 三格」压平，不引泛型也能表达

```ling
json.node(kind: int) -> *J
json.jnum(v: int) -> *J
json.jstr(v: str) -> *J
json.jbool(v: bool) -> *J
json.jnull() -> *J
json.jarr() -> *J
json.jobj() -> *J
json.set(o: *J, key: str, v: *J)
json.push(a: *J, v: *J)
json.at(a: *J, i: int) -> *J
json.nkids(a: *J) -> int
json.find(o: *J, key: str) -> *J
json.dig(o: *J, path: str) -> *J
    # 沿键路径取值：a.b.c 形式，找不到返回 null
json.has(o: *J, key: str) -> bool
json.cast_str(addr: int) -> str
json.esc(b: *bytes.Buf, s: str)
    # ---------- 序列化 ----------
json.dump_v(j: *J, b: *bytes.Buf)
json.dump(j: *J) -> str
json.skip_ws()
json.peek() -> int
json.parse_str_into() -> str
json.parse_num() -> int
json.parse_val() -> *J
json.parse_arr() -> *J
json.parse_obj() -> *J
json.parse(s: str) -> *J
```

---

## list

*动态数组*

```ling
list.new(cap: int) -> *List
list.grow(l: *List)
list.push(l: *List, v: int)
list.len(l: *List) -> int
list.get(l: *List, i: int) -> int
list.set(l: *List, i: int, v: int)
list.pop(l: *List) -> int
list.clear(l: *List)
list.to_str(l: *List) -> str
list.from_ints(s: []int) -> *List
    # 从切片造一个列表（元素按字长搬运）
list.reverse(l: *List)
    # ── 列表工具四件套（reverse / index_of / contains / unique）───────── 写待办清单、通讯录这类程序最常用的查找与整理。 原地反转：i、j 对向交换，到中间停。
list.index_of(l: *List, v: int) -> int
    # 查元素下标，找不到返回 -1（和 str.index_of 一致）。
list.contains(l: *List, v: int) -> bool
list.unique(l: *List) -> *List
    # 去重：返回一个新 list，保留每个值的首次出现顺序。 O(n²)——通用语言的小 list 够用；要快得用 map 做 seen 集合（map 模块已有）。
```

---

## map

*哈希表*

> 翎 · 整数哈希表（开放寻址 + 线性探测 + 自动扩容） 值也是 64 位字：可以是 int，也可以是 cast(int, ptr) 的指针。

```ling
map.new(cap: int) -> *Map
map.init(m: *Map, cap: int)
map.hash(k: int) -> int
map.grow(m: *Map)
map.slot(m: *Map, k: int) -> int
map.put(m: *Map, k: int, v: int)
map.get(m: *Map, k: int) -> int
map.get_or(m: *Map, k: int, dflt: int) -> int
map.has(m: *Map, k: int) -> bool
map.len(m: *Map) -> int
map.key_at(m: *Map, idx: int) -> int
    # 遍历：回调 fn(m, k, v) 形式没有，直接把第 idx 个已用键吐出来
map.val_at(m: *Map, idx: int) -> int
```

---

## math

*数学*

> 翎 · 数值：只有整数的世界里把这几件事做扎实

```ling
math.abs(x: int) -> int
    # 翎 · 数值：只有整数的世界里把这几件事做扎实
math.sign(x: int) -> int
math.min(a: int, b: int) -> int
math.max(a: int, b: int) -> int
math.clamp(x: int, lo: int, hi: int) -> int
math.pow(base: int, e: int) -> int
math.gcd(a: int, b: int) -> int
math.lcm(a: int, b: int) -> int
math.floordiv(a: int, b: int) -> int
    # 向下取整除（跟 / 的回零截断不同，负数才有区别）
math.mod(a: int, b: int) -> int
math.isqrt(n: int) -> int
math.is_prime(n: int) -> bool
math.count_primes(n: int) -> int
math.ewma(prev: int, sample: int, alpha_pct: int) -> int
    # 定长指数滑动平均：演示纯整数运算的稳
```

---

## mem

*内存池*

> WrenOS 的 EL0 没有 mmap/brk，可用内存就是映像里那块 .bss；所以语言堆 从一开始就设计成「静态区上的分配器」，在 Linux 上也照同一套跑。 块布局：[0]=next(*Blk) [8]=size [16..]=给用户的数据。 策略：bump 起步 + 首次适配空闲链表 + 大块尾部分裂。分配即清零。

```ling
mem.init()
mem.zero(p: *void, n: int)
mem.push_free(b: *Blk)
mem.alloc(n: int) -> *void
mem.free(p: *void)
mem.realloc(p: *void, old: int, n: int) -> *void
mem.stats() -> int
mem.oob(i: int, n: int)
mem.oob_at(i: int, n: int, where: str)
    # 带位置的版本：where 是 "文件:行"，由编译器塞进来。老程序仍走上面的 oob。
mem.divz(where: str)
    # 除数为 0。AArch64 的 sdiv 遇零不陷入、直接给 0 —— 那会悄悄算错，所以编译器 在每次除法/取模前显式判一次零，命中就走到这里。
mem.omem(need: int)
mem.nul()
mem.nul_at(where: str)
mem.defer_base() -> int
mem.defer_run(base: int)
mem.defer_push(f: *void, fp: int)
```

---

## os

*操作系统信息*

> 兼容层：有些教程/示例会写 `> os`，这里把它转到已有的模块。 翎本身没有叫 os 的标准库，文件、环境、时间分别是 fs / env / time。

```ling
os.exists(path: str) -> bool
    # 透传常用名字，写 `os` 也能用（实际是 fs/env/time 的别名）
os.read(path: str, buf: *byte, cap: int) -> int
os.write_bytes(path: str, p: *byte, n: int) -> int
os.getenv(k: str) -> str
```

---

## path

*路径处理*

> 翎 · 路径字符串处理（纯字符串，不碰文件系统）

```ling
path.sep() -> str
path.join(a: str, b: str) -> str
path.basename(p: str) -> str
path.dirname(p: str) -> str
path.ext(p: str) -> str
path.stem(p: str) -> str
path.is_abs(p: str) -> bool
path.norm(p: str) -> str
```

---

## rand

*随机数*

> 翎 · xorshift64*：不需要密码学，只需要可复现

```ling
rand.new(seed: int) -> *Rng
rand.next(r: *Rng) -> int
rand.below(r: *Rng, n: int) -> int
    # 取低位的非负数，别用 abs()：最小负数取负会溢出
rand.shuffle(r: *Rng, l: *list.List)
```

---

## sort

*排序*

```ling
sort.cmp_int(a: int, b: int) -> int
sort.cmp_desc(a: int, b: int) -> int
sort.cmp_mod10(a: int, b: int) -> int
sort.swap(l: *list.List, i: int, j: int)
sort.insertion(l: *list.List, cmp: *void)
sort.part(l: *list.List, lo: int, hi: int, cmp: *void) -> int
sort.range_qs(l: *list.List, lo: int, hi: int, cmp: *void)
sort.sort(l: *list.List, cmp: *void)
```

---

## str

*字符串（不可变，带长度）*

> 一个 str 值 = 指向 { len, bytes..., 0 } 的指针。带 NUL 是为了让 WrenOS 的 SYS_WRITE（只认 C 串）能零拷贝直接用 .data；带 len 是为了在 Linux 上 走 write(fd, buf, n) 那条更硬的路。两个系统都吃得下，就靠这一个布局。

```ling
str.make(n: int) -> str
str.at(s: str, i: int) -> byte
str.from_cstr(p: *byte) -> str
    # 从内核给的 C 串（argv/envp/uname）就地复制成翎的 str
str.contains(s: str, sub: str) -> bool
str.count_of(s: str, ch: byte) -> int
str.index(s: str, sub: str) -> int
str.trim(s: str) -> str
str.upper(s: str) -> str
str.repeat_char(ch: byte, n: int) -> str
str.from_bytes(p: *byte, n: int) -> str
str.eq(a: str, b: str) -> bool
str.ne(a: str, b: str) -> bool
str.starts(s: str, pre: str) -> bool
str.concat(a: str, b: str) -> str
str.cat3(a: str, b: str, c: str) -> str
str.num(v: int) -> str
    # 十进制：负数带符号（v1 不管 INT64_MIN 取负会溢出这件事，文档已写）
str.hex(v: int) -> str
str.pad(s: str, w: int) -> str
str.pad0(s: str, w: int) -> str
    # 右对齐、用 '0' 填充：pad0("7", 3) = "007" 与 pad() 的区别是填充字符 —— 时间/编号要的是补零，不是补空格
str.repeat(s: str, n: int) -> str
str.index_of(s: str, ch: byte) -> int
str.slice(s: str, from: int, to: int) -> str
str.hash(s: str) -> int
str.to_int(s: str) -> int
str.lower(s: str) -> str
    # ── 文本处理三件套（split / replace / lower）───────────────────────── 这三个是写工具程序（记事本、计算器、密码生成器）最常用、也最缺的。
str.replace(s: str, old: str, new: str) -> str
    # 把 s 里所有 old 子串换成 new。 逐字节扫描 + 原地匹配；old 为空串直接返回原串（否则会无限插入）。
str.split(s: str, sep: str) -> *list.List
    # 按 sep 把 s 切成若干段，返回一个 list（元素是 str 指针，按 int 字存）。 取回元素：cast(str, list.get(l, i))。 sep 为空串时整串作为一个元素返回（不逐字符拆，那意义不大且费内存）。
```

---

## test

*测试辅助*

> 翎 · 最小单测框架：计数 + 失败即报，done() 给退出码

```ling
test.suite() -> *Suite
test.quiet(q: bool)
test.section(name: str)
test.ok(cond: bool, msg: str)
test.eq_int(got: int, want: int, msg: str)
test.eq_str(got: str, want: str, msg: str)
test.passed() -> int
test.fail_count() -> int
test.total() -> int
test.done() -> int
```

---

## time

*时间*

> 翎 · 时间：只有内核愿意给的那部分，不给的就说 -1

```ling
time.uptime_ms() -> int
time.now_ms() -> int
time.elapsed_str(t: *Timer) -> str
time.sleep_ms(ms: int) -> int
time.hms(ms: int) -> str
    # 把毫秒拆成 h:m:s.mmm —— 打印用的穷办法，不引浮点
time.pad2(v: int) -> str
time.padn(v: int, w: int) -> str
time.timer() -> *Timer
time.start(t: *Timer)
time.stop(t: *Timer) -> int
time.elapsed(t: *Timer) -> int
```

---

## tty

*终端控制（光标/清屏/样式/256 色/真彩/标题/响铃）*

> ROADMAP 里点名缺的一块。全部走 ESC 序列，没有系统依赖： 输出一堆字节到标准输出，是不是真终端由调用方用 tty.is_tty() 判断。 为什么不做成「自动探测终端」：WrenOS 只有一个输出流，Android 上 有时是 logcat 而不是 tty。把「猜」交给调用方，这里只当字节生成器。

```ling
tty.home() -> str
    # ── 光标 ──────────────────────────────────────────────────────────────
tty.up(n: int) -> str
tty.down(n: int) -> str
tty.right(n: int) -> str
tty.left(n: int) -> str
tty.col(n: int) -> str
tty.row(n: int) -> str
tty.clear() -> str
    # ── 清屏 ──────────────────────────────────────────────────────────────
tty.clear_line() -> str
tty.clear_to_end() -> str
tty.scroll_up(n: int) -> str
tty.scroll_down(n: int) -> str
tty.style(n: int) -> str
    # ── 样式 ────────────────────────────────────────────────────────────── 0 复位 · 1 粗 · 2 淡 · 3 斜 · 4 下划线 · 5 闪烁 · 7 反显 · 9 删除线
tty.reset() -> str
tty.bold() -> str
tty.dim() -> str
tty.italic() -> str
tty.underline() -> str
tty.blink() -> str
tty.reverse() -> str
tty.strike() -> str
tty.fg(n: int) -> str
    # ── 颜色（8 色 + 亮色，前景 30-37 / 90-97，背景 40-47 / 100-107）──
tty.bg(n: int) -> str
tty.fg_bright(n: int) -> str
tty.bg_bright(n: int) -> str
tty.fg256(n: int) -> str
    # 256 色 / 真彩：终端支持时才好看，不支持就退化成原样
tty.bg256(n: int) -> str
tty.fg_rgb(r: int, g: int, b: int) -> str
tty.bg_rgb(r: int, g: int, b: int) -> str
tty.title(s: str) -> str
    # ── 窗口标题 / 响铃 ───────────────────────────────────────────────────
tty.bell() -> str
tty.wrap(s: str, style_seq: str) -> str
    # ── 把一段文本包上样式（省得记复位）──────────────────────────────────
tty.print(s: str)
    # ── 便捷输出：直接往标准输出打，不返回值 ─────────────────────────────
tty.println(s: str)
tty.at(col_n: int, row_n: int, s: str)
tty.paint(s: str, style_seq: str)
```

---

## ui

*声明式界面层（主题/布局原语/属性）*

> 翎运行时 · 声明式界面层（ui） 设计立场（回答"布局和逻辑要不要分家"）： 布局和逻辑用同一门语言，不引入 XML/JSON 之类的第二种布局语言。 布局本质是「数据」：ui 把界面描述成宿主协议流，谁渲染谁受益（终端/手机 IDE/ 以后 WrenOS 桌面都解析同一套 @@LING 协议）。 文件随你拆：小应用一个文件写完；大应用把界面画法单独放一个 .ling 模块 （比如 记事本界面.ling），主程序 `> 记事本界面` 引入 —— 语言层不强制。

```ling
ui.app(标题: str) -> int
ui.主题(win: int, 模式: str)
    # ── 主题 ──────────────────────────────────────────────────────────────
ui.极简(win: int)
ui.默认(win: int)
ui.配色(win: int, 主色: str, 背景: str, 文字: str)
    # 配色自由：六个十六进制位 RRGGBB，不带 #（宿主要什么格式自己转）
ui.布局开始(win: int, 种类: str)
    # ── 布局原语 ──────────────────────────────────────────────────────────
ui.行(win: int)
ui.列(win: int)
ui.卡片(win: int, 标题: str)
ui.布局结束(win: int)
ui.间距(win: int, 像素: int)
ui.属性(win: int, 键: str, 值: str)
    # 泛化扩展点：宿主自定义能力的逃生门（圆角/权重/边框/动画…都走这里）
ui.属性数(win: int, 键: str, 值: int)
ui.文本(win: int, 正文: str)
    # ── 控件（转调 gui，保持协议不变）─────────────────────────────────────
ui.状态(win: int, 状态文本: str)
ui.提示(win: int, 提示文本: str)
ui.输入(win: int, 提示文本: str) -> str
ui.按钮(win: int, 按钮文本: str) -> int
ui.刷新(win: int)
ui.关闭(win: int)
ui.重绘(win: int, 状态: int, 画法: *void)
    # ── 状态与重绘 ──────────────────────────────────────────────────────── 上面那些原语是"画一次"。真实的小应用是"状态变了就重画"—— 界面 = 状态的一个函数：同一段画法，喂不同的状态，画出来的不一样。 约定：画法是一个普通翎函数，签名 = 画法(w int, 状态 int) 重绘(w, n, 画法) 先发一条重绘协议，再调用画法把整棵界面树重新画一遍。 协议行让宿主知道"这是第 n 版界面"，不必猜该丢弃旧内容还是追加： @@LING:重绘:<窗口号>:<状态号>@@
ui.循环(win: int, 状态: int, times: int, 画法: *void)
    # 一个最小的重绘循环：跑 times 遍，每遍状态自增并重画。 事件驱动（event.queue + input_event）也行，直接把回调交给 重绘 即可。
```

---

## utf8

*UTF-8 文本处理（中文）*

> 背景：str 的 .len 是**字节数**。中文一个字占 3 字节，所以 str.slice(s, 0, 3) 只切出第一个字，str.slice(s, 0, 2) 会把汉字劈成半个。 这个模块提供「按字符」的视角：数字符、按字符切、字符↔字节偏移互转、显示宽度。 约定：字符索引 i 是**码点序号**（0 起），越界返回 -1 或空串，不 panic —— 文本处理里「越界」太常见，不该让调用方每次都先判边界。

```ling
utf8.seq_len(b: byte) -> int
    # 一个 UTF-8 序列的字节数：只看首字节。非法首字节返回 0。
utf8.is_cont(b: byte) -> bool
    # 续字节判定：0b10xxxxxx
utf8.seq_at(s: str, i: int) -> int
    # 位置 i 处**实际**该吃几个字节：首字节说 3 字节，但后面断了/不是续字节， 就得按实际能吃的算。不这么钳，解码会读到字符串 NUL 之后去（越界读堆）。
utf8.char_index(s: str, byteoff: int) -> int
    # 字节偏移 → 字符序号
utf8.byte_of_char(s: str, ci: int) -> int
    # 字符序号 → 字节偏移（越界返回 s.len，便于直接拿去当切片端点）
utf8.chars(s: str) -> int
    # 字符个数（码点数）。残缺序列各算一个字符，不吞。
utf8.cp_at_byte(s: str, off: int) -> int
    # 从**字节偏移**直接解出码点（越界返回 -1）。 有它才能一遍扫完：别用 char_at(byte_of_char(...)) 那种两趟写法， 在循环里会退化成 O(n²)。
utf8.char_at(s: str, ci: int) -> int
    # 第 i 个字符的码点值（越界返回 -1）
utf8.char_slice(s: str, from: int, to: int) -> str
    # 按**字符**切片（不是字节）：from 含、to 不含。端点自动钳到合法范围。
utf8.first(s: str, n: int) -> str
    # 前 n 个字符 / 后 n 个字符
utf8.last(s: str, n: int) -> str
utf8.nth(s: str, ci: int) -> str
    # 取第 i 个字符（返回单字符的 str，越界返回空串）
utf8.each(s: str, ctx: *void, f: *void)
    # 逐字符遍历：把每个字符交给回调。回调签名 fn(*void, str) -> void， 第二个参数是单字符 str（堆分配，简单但慢；够用）。
utf8.words(s: str) -> *list.List
    # 按 UTF-8 空白（空格/制表/换行/回车 + 全角空格 U+3000）分词， 返回 list（元素是 str 头指针，按运行时约定存成 int；用 word_at 取回来）。 中文不需要分词算法，这里只按空白切。
utf8.word_at(l: *list.List, i: int) -> str
    # 取第 i 个词（配合 words 用）
utf8.width(s: str) -> int
    # 显示宽度：ASCII 1 列，CJK（汉字/假名/全角）2 列，其余按 1 列算。 终端里对齐中文必须用它，不能用 .len（那是字节数）也不用 chars()（汉字是 2 列）。
utf8.is_wide(cp: int) -> bool
utf8.pad_width(s: str, w: int) -> str
    # 按显示宽度补空格（终端表格对齐用）：w 是目标列数
utf8.is_ascii(s: str) -> bool
    # 是否全是 ASCII（快速判断「要不要走 UTF-8 逻辑」）
utf8.encode(cp: int, out: *bytes.Buf)
    # 把码点编成 UTF-8（追加到 bytes 上）——给需要手写编码的场合
utf8.chr(cp: int) -> str
    # 单码点 → 单字符 str
```

---

## 手机

*手机能力（吐司/通知/震动/复制，输出 @@LING 指令由宿主执行）*

> ── 为什么是「协议」而不是直接调 API ──────────────────────────────── 翎程序跑在独立进程里（App 用 lingrun 装载后 fork 出来），那个进程里 没有 JVM、没有 JNIEnv —— 所以不能直接调 Android 的 NotificationManager 这些东西。解法：翎侧把指令按固定格式打到标准输出，宿主 App 读到后用 自己的权限去执行。

```ling
手机.通知(文本: str)
手机.吐司(文本: str)
手机.震动(毫秒: int)
手机.复制(文本: str)
```

---

合计 **359** 个函数。

## 常见坑

- **字符串长度**是属性不是函数：写 `s.len`，不是 `s.len()`。
- **遍历数组**必须写上界整数：`* i in 0..len(容器)`，循环体里取 `容器[i]`。
- **切片遍历**可以直接用变量名：`* x in 切片` 也行，但数组不行。
- **`> 模块` 要写在文件最上方**，且在 `= main()` 之前。
- 编译产物里的绝对地址是写死的；用 IDE 的「运行」按钮时基址会自动处理。
