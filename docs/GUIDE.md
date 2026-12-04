# 翎 · 使用指南（给第一次上手的人）

> 这份是**上手手册**：怎么装、怎么跑、项目怎么摆、常用活儿怎么干、出错了找哪一行。
> 想系统学语言本身，去看 [TUTORIAL.md](TUTORIAL.md)（17 课）；想知道为什么这么设计，
> 看 [SPEC.md](SPEC.md) 与 [ABI.md](ABI.md)。

---

## 0. 三分钟跑起第一个程序

先确认你手上有 `lingc` 和 `ling`（下面三种安装任选其一）。

```sh
ling run examples/hello.ling        # 编译 + 立刻在本机跑
```

看到就成功了：

```
目标=android(elf)  text=5580 rodata=1376 data+bss=263888  文件=16560 字节  映射=68 页
你好，翎！
这段文字跑在 android 上，进程号 12802
```

自己写第一个：新建 `hi.ling`

```
import "io"

fn main() -> int {
    io.println("你好，世界")
    io.println(6 * 7)
    return 0
}
```

```sh
ling run hi.ling
lingc -t wrenos -o hi.wren.o hi.ling     # 给自研 WrenOS 编一个
ling wren hi.ling                        # 直接丢进 QEMU 里的 WrenOS 跑，抓串口
```

### 换个写法：引线形式

同一门语言，还可以**每个逻辑行以标点开头**（v1.4 起）。上面那份 `hi.ling` 的引线写法：

```ling
> io

= main() int
  ! io.println("你好，世界")
  ! io.println(6 * 7)
  ^ 0
```

规则就三条：**标记在行首**、**块靠缩进**、**一条语句一行**。标记表：

| `>` 引入 | `:` 类型 | `=` 函数 | `@` 声明 | `$` 赋值 |
|---|---|---|---|---|
| `!` 调用 | `^` 返回 | `?` 条件 | `\` 否则 | `~` 循环 |
| `*` 遍历 | `#` 注释 | `~ (跳出)` | `~ (继续)` | |

三种形式（中文、ASCII、引线）**共用同一套 token，逐词可以互换**；老代码不用改。
但有一条例外要说清楚：**「是不是引线文件」是按整个文件判的**——文件里只要有一个逻辑
行首是 `^` `$` `\` `@` 之一，整文件就按引线解析（块靠缩进、行首标记有专义）；
否则按经典形式解析（`{ }` 分块、语句用换行/`;` 分隔）。所以别在同一个文件里
一半写 `{ }`、一半写缩进。三种形式之间「混着写」指的是**同名 token 可互换**，
不是「块结构可混」。

什么时候用哪种：初学/写脚本用引线形式最省事；要和别人共享、或需要老代码风格时用
另外两种。`examples/tour_lead.ling` 是引线形式的完整示范，`tour.ling` / `tour_cn.ling`
是同一程序的 ASCII / 中文形式。

---

## 1. 三种安装方式

### A. 就用这个仓库（开发/学习用）
```sh
sh scripts/build.sh          # 编 lingc，并顺手核对机器码编码 + 后端契约
export LING_HOME=$PWD/rt     # 运行时库的位置
export PATH=$PWD/build:$PATH
```

### B. 装到系统里（日常用，推荐）
```sh
sh scripts/install.sh        # 把 lingc / ling 装进 /usr/local/bin，LING_HOME 指向本仓库 rt/
```
之后在任何目录都能：
```sh
ling run /path/to/x.ling
ling deps /path/to/x.ling
```

### C. 用发布出去的压缩包（拿到就能跑，不需要源码）
```sh
cd ../releases                             # 或你下载/拷贝到的机器
sha256sum -c SHA256SUMS-v1.1.4.txt          # 先验包
tar xzf ling-v1.1.4-aarch64-linux.tar.gz
cd ling-v1.1.4
export PATH=$PWD/bin:$PATH LING_HOME=$PWD/rt
ling version                                # 翎 (Ling) lingc 1.1.4
ling run examples/hello.ling
```

> **手机共享存储的坑（先知道，免得白试半小时）**：原始开发机上 `/var/minis/mounts/...` 这类挂载点
> **不带执行位**，`git init` 也不让建。所以：源码放那儿没问题，**二进制要跑就装在
> `/usr/local/bin` 或 `/tmp`、工作区**。脚本已经会自己找能执行的构建目录
> （`scripts/lingc_path.sh` 是真跑一次 `--version` 判断的，不看权限位）。

### 环境变量一览

| 变量 | 作用 | 默认 |
|---|---|---|
| `LING_HOME` | 运行时库根目录（下面有 `common/` 和 `<目标>/`） | 从可执行文件位置推断 |
| `LINGPATH` | 冒号分隔的包搜索目录，**优先级最高** | 无 |
| `LINGC` | 指定用哪个 lingc | 自动找 |
| `WRENOS_SRC` | WrenOS 源码树位置（`ling wren` 用） | 无默认值，不设就跳过 QEMU 那一步 |
| `RELEASE_DIR` | 发布产物目录 | `../releases` |

---

## 2. 一个翎项目该长什么样

```
我的项目/
├── main.ling            # 入口：import 需要的库，写 fn main() -> int
├── libs/                # 只有这个项目用的包（自动被搜到）
│   └── myutils/
│       ├── pkg.info     #   name = myutils
│       │                #   version = 0.1.0
│       └── main.ling    #   import "myutils"
├── third/               # 别人的包，想搜得到就 LINGPATH=third 或 ling install
└── README.md
```

- 一个 `.ling` 文件 = 一个模块，模块名 = 文件名；跨目录用点：`import "myutils.text"`。
- `fn main() -> int` 是入口；返回整数就是进程退出码。
- 不想每次 `-I`：`export LINGPATH=$PWD/third:$PWD/libs`。

---

## 3. 常用活儿（照着改就能用）

### 3.1 打印与字符串
```
import "io"
io.println("数字：" + str.num(42))          # 字符串不做隐式转换，数字先 str.num
io.println(str.pad("右对齐", 12) + "|")
io.println(str.hex(4095))
io.println("去掉首尾空白=[" + str.trim("  hi  ") + "]")
```

### 3.2 命令行参数 / 环境变量
```
import "io"
import "args"
import "env"

fn main() -> int {
    if args.flag("--help") { io.println("用法：prog [-v] <文件>"); return 0 }
    io.println("目标=" + args.value_of("-o"))
    io.println("HOME=" + env.get("HOME"))
    for i in 0..args.user_count() { io.println(args.get(i)) }
    return 0
}
```
> WrenOS 的 EL0 目前没有参数向量：`args.count()` 返回 0，不是 bug，是那个系统没给。

### 3.3 读文件 / 写文件 / 追加日志
```
import "io"
import "fs"

fn main() -> int {
    var buf = slice(byte, 4096)
    var txt = fs.read_str("/etc/hostname", buf.data, 4096)
    io.println("读到=" + str.num(txt.len) + " 字节: " + txt)
    fs.write_str("/tmp/out.txt", "第一行\n")
    fs.append_str("/tmp/out.txt", "第二行\n")

    var log = fs.log_open("/tmp/我的应用.log")      # 一行一条，带时间戳与序号
    fs.log_line(log, "启动")
    fs.log_line(log, "处理完 " + str.num(7) + " 条")
    return 0
}
```
> WrenOS 用户态只有读（`SYS_READ` 读 RAMFS），没有写调用 → `fs.write_*` 返回 -1，不假装成功。

### 3.4 计数 / 分组：哈希表
```
import "io"
import "map"
import "str"

fn main() -> int {
    var m = map.new(16)
    for w in 0..5 { map.put(m, w, map.get_or(m, w, 0) + 1) }
    io.println("项数=" + str.num(map.len(m)))
    for i in 0..map.len(m) {
        io.print("键 ") io.print(map.key_at(m, i))
        io.print(" 值 ") io.println(map.val_at(m, i))
    }
    return 0
}
```
字符串想当键就先 `str.hash(s)` 变成整数（值是 64 位字，指针也塞得下：
`map.put(m, str.hash(w), cast(int, w))` 存词本体，取回 `cast(str, map.get(m, k))`）。

### 3.5 排序（比较器是函数指针）
```
import "io"
import "list"
import "sort"

fn cmp_by_len(a: int, b: int) -> int {          # 传进来的是 cast(int, str)
    var x = cast(str, a)
    var y = cast(str, b)
    return x.len - y.len                         # 长度升序
}

fn main() -> int {
    var l = list.new(4)
    list.push(l, cast(int, "kiwi"))
    list.push(l, cast(int, "banana"))
    list.push(l, cast(int, "fig"))
    sort.sort(l, cmp_by_len)
    io.println(l.to_str())                       # ["fig","kiwi","banana"]
    return 0
}
```
> 翎**没有闭包**：比较器只能读全局或参数。要它读你的表，就先给全局赋值再调用
> （顺序写反会当场段错误 —— 这是新人最常踩的一个）。

### 3.6 JSON：组装与解析
```
import "io"
import "json"

fn main() -> int {
    var o = json.jobj()
    json.set(o, "名字", json.jstr("翎"))
    json.set(o, "版本", json.jnum(1101))
    var t = json.jarr()
    json.push(t, json.jstr("os"))
    json.push(t, json.jbool(true))
    json.set(o, "tags", t)
    io.println(json.dump(o))                     # {"名字":"翎","版本":1101,"tags":["os",true]}

    var back = json.parse(json.dump(o))
    io.println(json.dig(back, "名字").str)       # 翎
    return 0
}
```

### 3.7 动态容器与运行时文本
```ling
import "io"
import "dyn"

fn main() -> int {
    var v = dyn.vec(2)
    dyn.push(v, 10)
    dyn.push(v, 20)
    dyn.push(v, 30)                 # 运行时自动扩容
    dyn.set(v, 1, 99)

    var t = dyn.text()
    dyn.add(t, "数量=")
    dyn.add_num(t, dyn.len(v))
    io.println(dyn.string(t))
    dyn.text_free(t)
    dyn.free(v)
    return 0
}
```
`dyn.Vec` 是运行时可增长的 64 位元素容器；`dyn.Text` 是动态文本构造器，适合循环中持续生成输出。

### 3.8 动态事件与手机效果
```ling
import "event"
import "time"
import "手机"

fn on_tick(kind: int, value: int) {
    手机.通知("事件=" + str.num(kind) + " 值=" + str.num(value))
    手机.震动(80)
}

fn main() -> int {
    var q = event.queue(2)
    var now = time.now_ms()
    var beat = event.every(q, now + 200, 500, 1, 10, on_tick)
    event.add(q, now + 400, 2, 20, on_tick)
    while event.alive(q) > 0 {
        event.poll(q, time.now_ms())
        if time.now_ms() >= now + 2000 {
            event.cancel(q, beat)       # 按 id 取消周期事件
        }
        time.sleep_ms(50)
    }
    event.free(q)
    return 0
}
```
事件队列会在运行时自动扩容，按到期时间派发函数指针回调。`event.add` 是一次性事件；`event.every` 返回周期事件 id，可用 `event.cancel` 取消，避免通知、震动这类效果无限触发。手机模块把回调产生的通知、Toast、震动转换成宿主协议。

### 3.10 一行显示一个界面
```ling
import "gui"

fn main() -> int {
    var w = gui.window("翎小应用")
    gui.text(w, "你好，我是 Ling GUI 协议")
    var clicked = gui.button(w, "保存")
    if clicked == 0 {
        gui.text(w, "已保存")
    }
    gui.close(w)
    return 0
}
```
`gui.window` 会发出 `@@LING:界面:<窗口号>:<标题>@@`。窗口号由运行时自动分配；宿主程序看到这条协议后，就可以真正弹出窗口、卡片或手机界面。终端里会显示协议文本；手机 App 或 IDE 宿主可以把它渲染成真实 UI。

状态与提示适合做轻量视觉层次：
```ling
import "gui"

fn main() -> int {
    var win = gui.window("状态与提示")
    gui.status(win, "已保存")
    gui.hint(win, "写一句今天要做的事")
    gui.close(win)
    return 0
}
```

更完整的输入/刷新写法：
```ling
import "gui"

fn main() -> int {
    var w = gui.window("翎记事本")
    var note = gui.input(w, "写点内容")
    gui.refresh(w)
    if note.len == 0 {
        gui.text(w, "还没有内容")
    } else {
        gui.text(w, "已记录：" + note)
    }
    gui.close(w)
    return 0
}
```
`gui.input` 会发出 `@@LING:输入:<窗口号>:<提示文本>@@` 并同步等待宿主回传用户输入；`gui.refresh` 会发出 `@@LING:刷新:<窗口号>@@`，告诉宿主重绘当前窗口。


### 3.11 输入事件
```ling
import "io"
import "input_event"

fn main() -> int {
    io.println("输入两行；quit 退出")
    input_event.pump(1, 10000)
    return 0
}
```
`input_event.pump` 会把标准输入行转换成 `@@LING:输入:事件号:文本@@` 宿主协议。这样电脑终端、手机 App、宿主程序都能识别同一种输入事件。

### 3.12 计时与随机
```
import "io"
import "time"
import "rand"

fn main() -> int {
    var r = rand.new(20260915)                    # 同种子同结果，可复现
    for i in 0..5 { io.print(rand.below(r, 100)) io.print(" ") }
    io.nl()
    var t = time.timer()
    time.start(t)
    var s = 0
    for i in 0..200000 { s += i % 7 }
    io.println("acc=" + str.num(s) + " 耗时=" + time.elapsed_str(t))
    return 0
}
```

### 3.14 声明式界面层（ui）
```ling
import "ui"

fn main() -> int {
    var w = ui.app("极简待办")
    ui.极简(w)
    ui.行(w)
    ui.卡片(w, "今天")
    ui.文本(w, "· 继续写翎")
    ui.布局结束(w)
    ui.布局结束(w)
    ui.状态(w, "1 项")
    ui.关闭(w)
    return 0
}
```
`ui` 在 `gui` 之上加了主题（`极简/默认/配色`）、布局原语（`行/列/卡片/间距`）和一个
泛化扩展点 `属性(win, 键, 值)` —— 宿主不认识的属性行可以忽略，认识的就能自定义渲染，
所以用原语拼界面没有上限。

**布局和逻辑要不要分两个文件？** 不用二选一：两者都是翎，文件随你拆。小应用一个
文件写完（见 `上手/14-极简界面.ling`）；界面复杂了，就把画法单独放一个模块
（如 `上手/记事本界面.ling`），主程序 `> 记事本界面` 引入（见
`上手/15-界面与逻辑分离.ling`）。改界面只动界面文件，业务一行不碰。
这套 `@@LING:` 协议同时是以后 WrenOS/AuroraOS 桌面的渲染 ABI —— 同一份
界面代码，手机 IDE 和自研系统桌面都能画。

### 3.15 状态重绘：界面是状态的函数
上面都是「画一次」。真实的小应用是「状态变了就重画」——把画法写成一个普通函数，
`ui.重绘` 每次喂它一个状态，就重新画一遍整棵树：

```ling
import "io"
import "ui"
import "str"

fn 画(w: int, 计数: int) {
    ui.行(w)
    ui.卡片(w, "计数器")
    ui.文本(w, "当前：" + str.num(计数))
    if 计数 > 0 { ui.状态(w, "有内容") } else { ui.状态(w, "空") }
    ui.布局结束(w)
}

fn main() -> int {
    var w = ui.app("状态重绘")
    ui.极简(w)
    ui.重绘(w, 0, 画)        # 第 0 版：空
    ui.重绘(w, 1, 画)        # 第 1 版：有内容
    ui.关闭(w)
    return 0
}
```

`ui.重绘(win, 状态, 画法)` 会先发一条 `@@LING:重绘:<窗口号>:<状态号>@@`，
宿主据此知道「这是第几版界面」，可以丢弃旧内容再画、也可以做转场 —— 协议不替宿主决定。
`画法` 就是普通函数（`fn(win: int, 状态: int)`），所以它可以是界面模块里的任何函数，
也可以用 `event` 的回调驱动：状态从事件里来，重绘在回调里发生。
`ui.循环(win, 起始状态, 次数, 画法)` 是最小的一次性版本，方便先跑通。

> 为什么状态用 `int`？因为翎的契约是「一切值 8 字节」。状态本身可以是一个整数、
> 也可以是 `*dyn.Vec` 的地址（`cast(int, 指针)`）；需要更复杂的状态就传指针，
> 界面层不去规定你的状态长什么样 —— 它只规定「状态进、界面出」这一件事。

### 3.13 给自己的代码写测试
```
import "test"
import "math"

fn main() -> int {
    test.section("math")
    test.eq_int(math.gcd(48, 18), 6, "gcd")
    test.ok(math.is_prime(104729), "104729 是素数")
    return test.done()                            # 失败数当退出码
}
```

---

## 4. 库与包：怎么装、怎么查、怎么发布

```sh
ling deps  main.ling          # 解析到的模块 + 包版本 + 源内容哈希
ling list                     # 各处能发现的包
ling install ./myutils        # 复制进 ~/.ling/lib（LINGPATH 自动搜到）
```

`ling deps` 输出示例：

```
io             stdlib     7aff176c7680a699
str            stdlib     a4a4940dc42a7737
textkit        0.3.1      5fae186d9996bad9
main           app        2ab668d595b9286e
```

同一张表**烘进你的二进制**，程序里 `ling_deps()` 就能读出来 —— 半年后只剩一个裸文件，
也能知道它是用哪个版本的哪些代码编的。这就是"持久"落到工具链上的样子。

写一个包只要一个目录：

```
myutils/pkg.info      name = myutils
                      version = 0.1.0
                      summary = 我的一些小工具
myutils/main.ling     import "str"  …
myutils/net.ling      → 使用方写 import "myutils.net"
```

没有 registry，没有 lockfile，不联网。版本找不到就记 `unversioned`，**不猜**。

---

## 5. 出软件版本（发布）

版本号**只有一个来源**：仓库根的 `VERSION` 文件。它会被注入编译器
（`lingc --version`）、写进依赖表头，程序里 `ling_version()` 也读它。

```sh
vim CHANGELOG.md          # 先写清这版做了什么、修了什么
printf '1.2.0\n' > VERSION
sh scripts/release.sh     # 或 sh scripts/release.sh 1.2.0
```

发布脚本会依次做这些事，**任何一步红就不发布**（这里列的是 `scripts/release.sh`
第 `[1/6]` 段真实跑的那些门禁，不是简化版）：

1. `scripts/build.sh`：编 lingc + 机器码编码逐条对照 GNU as + 后端接口契约
2. `tests/run.sh`：所有示例/测试在 6 个目标上编译 + 容器结构校验 + 本机运行输出逐字比对
3. `tests/cli.sh`：越界/堆尽/断言三条诊断路径与退出码
4. `tests/fuzz.sh` · `fuzz_cjk.sh` · `probe_cjk.sh` · `tools/fuzz_lead.py`：语法/CJK/
   引线形式的随机与边界探针
5. `tools/doc_check.py`：文档（含 `../上手`）里的翎代码块逐个编译 —— 文档说谎就红
6. `tools/prove_direct.sh`：把 lingc 单独丢进空目录、清空 PATH，证明它直出机器码
7. `bootstrap/run.sh` + `tools/fuzz_bootstrap.py`：自举编译器与宿主编译器的差分
8. `tools/gen_api_doc.py` + `tools/doc_facts.py`：库 API 手册重新生成，且文档里的
   数字（模块/函数/内建/编码器/版本号）必须与源码一致
9. QEMU 里的 WrenOS 与本机输出**逐字比对**（没 qemu 或没设 `WRENOS_SRC` 会跳过并说明）
10. 组装可执行包（含 `bin/lingc`、`rt/`、示例、测试、文档、`src/`）并做版本自检
11. 打 `ling-v<版本>-aarch64-linux.tar.gz` 与 `ling-v<版本>-src.tar.gz`、生成
    `SHA256SUMS.txt` / `SHA256SUMS-v<版本>.txt` / `RELEASE-NOTES*.md` / `INDEX.md`
12. **解包自检**：在干净临时目录里按说明文档的命令真跑一遍
13. `git commit` + `git tag v<版本>`

产物默认在 `../releases/`，长这样：

```
INDEX.md                              所有版本一表看全
ling-v1.1.1-aarch64-linux.tar.gz      拿来就能跑
ling-v1.1.1-src.tar.gz                源码 + 文档 + 测试
SHA256SUMS-v1.1.1.txt
RELEASE-NOTES-v1.1.1.md
```

版本号约定（语义化）：**主版本**=语言语义不兼容；**次版本**=加能力不破坏旧代码；
**修订号**=只修 bug。

---

## 6. 出错了找哪一行

| 症状 | 大概率原因 | 怎么办 |
|---|---|---|
| `Permission denied` 跑二进制 | 在共享存储上执行文件 | 换 `/usr/local/bin`（`sh scripts/install.sh`）或工作区/tmp |
| `cc1: fatal error: .../src/lingc.c` | 发行包里没带源码 | 用 `-src` 包，或用二进制包自带的 `bin/lingc` |
| `未定义 'xxx'` | 没 `import` 那个模块，或名字打错 | 补 `import "模块"`；跨模块写 `mod.name` |
| `没有匹配的重载 ... 同名候选：...` | 参数类型/个数对不上 | 错误里已经列出候选签名，按它对齐或 `cast` |
| `不能把 int 赋给 bool`（或反之） | 翎不做隐式转换 | 显式比较 `!= 0`，或 `cast(T, x)` |
| `+ 不能用于 int 与 str` | 拼接不做数字自动转字符串 | `str.num(x)` 先转 |
| `内建函数名被抢`（`alloc/slice/len` 之类） | 你自己有同名函数 | 用限定名调用它：`mem.alloc(...)` |
| 段错误（尤其排序/回调里） | 比较器依赖的全局还没赋值 | 调用**前**先准备好状态（翎没有闭包） |
| 读文件返回 0 字节、追加变覆盖 | 号表/旗标错（本项目修过） | 升级到 ≥ v1.1.1；自定义后端时按 `rt/INTERFACE.txt` |
| `语言堆不够` (退出 105) | 默认堆小 | `lingc --heap=8388608`（**只收字节数**：`--heap=8M` 会被 `atol` 读成 8 字节；WrenOS 目标注意 64 页上限） |
| `下标越界：索引 X 超出长度 Y` (102) | 真越界 | 修代码；性能热路径可 `--no-bounds` |
| 在 WrenOS 上编译报"超出 64 页" | 镜像太大 | `--heap=` 调小、别一次 import 一堆、少打常量 |
| `sleep_ms` 返回 -14 | PRoot 沙箱不转发该调用 | 在原生 shell 里用；或改用自旋/`yield` |

退出码：`0` 正常 / `101` 断言 / `102` 越界 / `103` 空指针 / `104` defer 栈满 / `105` 堆尽 / `106` 除零。

---

## 7. 命令与选项速查

```sh
ling run x.ling                # 本机编 + 跑
ling build x.ling -t wrenos    # 只编
ling wren  x.ling              # QEMU 里的 WrenOS 真跑，打串口
ling cross x.ling              # 同一份源码 WrenOS vs 本机逐字比对
ling deps  x.ling              # 模块 + 版本 + 源哈希
ling list / install <目录> / version / test / enc
```

```
lingc [-t 目标] [-o 输出] [--heap=N] [--no-bounds] [--no-dce] [--nil-check]
      [-I 目录] [--deps] [--print-deps] [-v] [--run] [--targets] [--version] 文件.ling
```

- `-t` 可选：`wrenos linux android freebsd darwin windows`（`lingc --targets` 看表）
- `-v`：打印每个函数栈帧、引用分析结果（保留/剔除多少函数）、符号表（PC → 函数名，崩了能对上号）
- `--run`：编完立刻跑（只对 `linux/android` 有意义）

---

## 8. 带新人时建议走的顺序

1. 先 `ling run examples/hello.ling`，让他在 30 秒内看到字出来。
2. 让他改 `hi.ling`：加一行打印、把 42 换成自己的数 —— 只会遇到一种错误：
   类型不匹配，而错误信息里带候选签名。
3. 第 3 节挑两三个配方：读文件、词频计数、排序。这三个覆盖了 80% 的日常需求。
4. 再讲"翎的怪脾气"：不做隐式转换、没有闭包、内建名是保留字、聚合形参是引用。
   每条都让他**故意踩一次**（比较器全局不赋值 → 段错误；`if n {}` → 编译失败）。
5. 最后让他自己写一个小包 + `ling deps` 看指纹，明白"版本烘进二进制"是怎么回事。
6. 想上自己那个系统：`ling wren` —— 看到 `running ling at EL0` 那行，比讲十句都管用。