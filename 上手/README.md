# 上手（从这里开始）

这些示例都在**外部文件夹**里，手机上用文件管理器就能打开改。改完回终端跑一条命令看结果。

## 一、跑起来

```sh
ling run 01-你好.ling
```

三个动作：编译 → 生成机器码 → 立刻运行。

自己新建一个文件，比如 `我的.ling`：

```ling
> io

= main() int
  ! io.println("我改了这里")
  ^ 0
```

再跑：`ling run 我的.ling`

> 程序接收命令行参数：`ling run 07-命令行与文件.ling 某个文件` —— 文件名之后的都传给程序。

## 二、十六个示例，按顺序看

| 文件 | 讲什么 | 跑出来的结果 |
|---|---|---|
| `01-你好.ling` | 最小的完整程序长什么样 | `你好，我写的第一个程序` |
| `02-变量与算术.ling` | 变量、`+ - * / %`、字符串拼接 | 42 / 80 / 6 / 0 / 你好，小翎！ |
| `03-条件与循环.ling` | `?` `\` 分支、`~` 循环、跳出、继续 | 优 / 及格 / 不及格，再数 1..7 |
| `04-函数与递归.ling` | 定义函数、传参、递归 | 81 / 42 / 斐波那契数列 |
| `05-结构体.ling` | 自定义类型、字段、函数收结构体 | 1001 / true / false |
| `06-数组与遍历.ling` | 数组、下标、遍历求平均和最大 | 410 / 82 / 95 |
| `07-命令行与文件.ling` | 读参数、读文件、按字节统计 | 打印字节数与行数 |
| `08-猜数字.ling` | **从键盘读输入**（`io.ask_int` / `io.eof`） | 你猜一个数，它告诉大小 |
| `09-密码生成器.ling` | `str.slice` 随机取字符拼接、长度校验 | 随机生成指定长度密码 |
| `10-手机指令.ling` | 翎程序直接调手机：通知/吐司/震动/复制 | 手机真的弹通知、真的震 |
| `11-动态手机效果.ling` | 事件队列：定时触发、周期效果、到点取消 | 到点才震动，循环效果能停 |
| `12-手机输入事件.ling` | 把键盘输入转成输入事件协议 | 每行输入变一条事件 |
| `13-小应用界面.ling` | `gui` 协议：窗口/文本/输入/刷新/状态 | 终端打出界面协议，宿主可渲染 |
| `14-极简界面.ling` | `ui` 声明式界面层：主题/卡片/间距 | 一套布局原语拼出整屏 |
| `15-界面与逻辑分离.ling` | 界面单独放一个模块，main 只管业务 | 改界面不动业务一行 |
| `16-状态重绘.ling` | 界面 = 状态的函数：`ui.重绘` | 状态变，界面整树重画 |
| `中文词频.ling` | 中文文本按字符统计、宽度对齐 | 词频表 |

## 二·五、让程序听你说话（读输入）

写猜数字、问答这类程序，需要**从键盘读一行**。三个函数，都在 `io` 里：

```ling
> io
> str

= main() int
  @ 名字 str = io.ask("你叫什么？")          # 先打提示，再读一行
  ! io.println("你好，" + 名字)

  @ 岁数 int = io.ask_int("多大了？", 0)      # 读一行当整数，不是数字就给 0
  ! io.println("明年你就 " + str.num(岁数 + 1) + " 岁")

  @ 下一行 str = io.read_line()               # 只要一行，不要提示
  ^ 0
```

| 函数 | 做什么 |
|---|---|
| `io.read_line()` | 读一行，**返回值不含换行符** |
| `io.ask(提示)` | 先打印提示，再读一行 |
| `io.ask_int(提示, 兜底值)` | 读一行并转成整数；不是数字返回兜底值（**不会崩**） |
| `io.eof()` | 输入是不是已经结束了（读到 EOF） |
| `io.reset_input()` | 重置输入状态，想重新读一段时用 |

**怎么知道「用户敲完了」**：`read_line` 返回**空串**（长度 0）。所以循环要配 `io.eof()`：

```ling
> io

= main() int
  ~ true
    @ 行 str = io.read_line()
    ? io.eof()
      ~ (跳出)                 # 真的没有更多输入了
    ! io.println("收到：" + 行)
  ^ 0
```

> 为什么不用 `null` 判断？`str` 是**值类型**，返回不了 `null`（只有 `json` 这类
> 指针类型能返回 null）。写 `? 行 == null` 编译不过，编译器会告诉你类型不符。
> 用空串 + `io.eof()` 就能把「用户敲了空行」和「输入结束」分开。

完整可跑的版本见 `08-猜数字.ling`：它会判非法输入、判 EOF、最后报次数。

> **在 IDE 里怎么用**：这个 IDE 是「运行前一次性喂输入」的模型，不是交互式终端。
> 点开代码框下面的「程序输入（stdin）」折叠栏，把程序要读的每一行**按顺序**写进去
> （猜数字就写若干行答案），再点运行 —— 程序从 stdin 读到这些行。
> 它没有「输入框 + 发送按钮」，也没有「停止」按钮：跑完就结束，超时由服务端 CPU 限制兜底。
> 想真正边跑边输入，用命令行：`ling run 08-猜数字.ling`。

---

## 三、语法速查（引线形式）

**每个逻辑行以「一个标点 + 空格」开头**，标点就是这行的角色。块用**缩进**，
不用花括号；一条语句一行。

| 标记 | 作用 | 例子 |
|---|---|---|
| `>` | 引入模块 | `> io` |
| `:` | 定义类型 | `: 学生` |
| `=` | 定义函数 | `= 加法(a int, b int) int` |
| `@` | 声明变量 | `@ 总数 int = 0` |
| `$` | 赋值 | `$ 总数 = 总数 + 1` |
| `!` | 调用 | `! io.println(总数)` |
| `^` | 返回 | `^ 总数` |
| `?` | 条件 | `? 分数 >= 60` |
| `\` | 否则 / 否则若 | `\ 分数 >= 30` |
| `~` | 循环 / 跳出 / 继续 | `~ i < 10` · `~ (跳出)` |
| `*` | 遍历 | `* i in 0..len(数组)` |
| `#` | 注释 | `# 到行尾` |

关于标记，只要记两条：

* **标记只在行首有专义。** 行中的 `* ~ > ? : = ^` 还是普通运算符，
  所以 `^ 0` 是返回，而 `a ^ b` 是异或 —— 老代码一个字不用改。
* **块就是缩进。** 同一块里所有行的缩进要一致；`\` 要和它的 `?` 对齐。

## 四、编给别的系统

同一份源码，一条命令换一个目标：

```sh
lingc -t linux   -o a.elf   我的.ling    # Linux（也是这台手机跑的那种）
lingc -t wrenos  -o a.wren  我的.ling    # 自研内核 WrenOS（QEMU 真跑，EL0 用户态）
lingc -t darwin  -o a.macho 我的.ling    # macOS / ARM64
lingc -t windows -o a.exe   我的.ling    # Windows / ARM64
lingc -t freebsd -o a.fbsd  我的.ling    # FreeBSD
lingc -t android -o a.and   我的.ling    # Android
```

想看生成的机器码长什么样：

```sh
ling build 我的.ling                    # 产物是 我的.wrenos.o（默认目标是 wrenos；
                                       # 要 linux 就加 -t linux → 我的.linux.o）
ling disasm 我的.linux.o                # 反汇编
```

## 五、想看更多

* `ling` —— 所有命令
* `../ling/docs/GUIDE.md` —— 完整上手手册（读文件、词频、排序、JSON、日志、测试）
* `../ling/examples/` —— 教程级示例，`tour_lead.ling` 是引线形式的完整示范
* `../ling/tests/` —— 回归用例，想看某个语法怎么用就翻这里

---

## ⚠️ 库怎么用（这一节以前缺了，导致"库好像不存在"）

标准库有 **28 个模块、359 个函数**，全都在 `ling/rt/common/` 里，也全打包进了 IDE。
数字不用背：`python3 tools/gen_api_doc.py` 会从源码重新生成手册，以生成结果为准。
用之前先看手册：**[库API手册.md](../库API手册.md)**

引入方式（必须写在文件最上方）：

```
> io
> str

= main() int
  ! io.println(str.upper("abc"))
  ^ 0
```

### 最容易踩的 6 个坑

| 你以为的 | 实际是 | 说明 |
|---|---|---|
| `s.len()` | `s.len` | 长度是**属性**，不是函数 |
| `map.set(m,"k",v)` | `map.put(m, 1, 100)` | **键是 int，不是 str**；也没有 set |
| `fmt.sprintf(...)` | `fmt.kv/fmt.line/fmt.join_nums` | fmt 里**没有** sprintf |
| `sort.ints(a, n)` | `sort.sort(list, sort.cmp_int)` | 排序排的是 **list**，不是数组 |
| `time.now()` | `time.now_ms()` | 毫秒，返回 uptime |
| `os.name()` | `os.exists/read/write_bytes` | os 里没有 name |

### 库的真实"长度"

| 模块 | 函数数 | 你会先用到 |
|---|---|---|
| io | 27 | `io.println` `io.ask` `io.ask_int` `io.read_line` `io.eof` |
| str | 27 | `str.upper` `str.slice` `str.contains` `str.num` `str.to_int` |
| json | 26 | `json.jobj` `json.set` `json.find` `json.jarr` `json.push` |
| dyn | 15 | `dyn.vec` `dyn.push` `dyn.get` `dyn.text` `dyn.add` |
| utf8 | 21 | `utf8.width` `utf8.chars` `utf8.char_slice` `utf8.words` |
| math | 14 | `math.abs` `math.max` `math.min` |
| list | 14 | `list.new` `list.push` `list.get` `list.set` `list.pop` |
| mem | 13 | `mem.alloc` `mem.free` |
| event | 13 | `event.add` `event.every` `event.poll` `event.cancel` |
| map | 12 | `map.new` `map.put` `map.get` `map.get_or` `map.has` |
| fs | 12 | `fs.exists` `fs.read` `fs.write_bytes` |
| time | 11 | `time.now_ms` `time.hms` `time.timer` |
| bytes | 11 | `bytes.new` `bytes.put` `bytes.put_str` `bytes.to_str` |
| ui | 22 | `ui.app` `ui.极简` `ui.行/列/卡片` `ui.重绘` `ui.输入` |
| test | 10 | `test.eq_int` `test.eq_str` `test.passed` |
| args | 10 | `args.count` `args.at` |
| gui | 10 | `gui.window` `gui.text` `gui.input` `gui.button` `gui.refresh` |
| sort | 8 | `sort.sort` `sort.cmp_int` `sort.cmp_desc` |
| path | 8 | `path.join` `path.basename` `path.ext` `path.stem` |
| fmt | 5 | `fmt.kv` `fmt.line` `fmt.join_nums` |
| rand | 4 | `rand.new(seed)` `rand.below` `rand.next` |
| env | 4 | `env.get` `env.has` |
| os | 4 | `os.exists` `os.read` `os.write_bytes` |
| 手机 | 4 | `手机.吐司` `手机.通知` `手机.震动` `手机.复制` |
| input_event | 1 | `input_event.pump`（输入行 → 事件协议） |

> 注：部分库（如 `fs`/`args`）依赖文件系统与命令行，在 IDE 里跑要看设备权限和传入参数。

---

## ⚠️ `@` 和 `$` 别搞混（新手第一大坑）

引线形式里这两个符号**长得像、意思完全相反**：

| 符号 | 含义 | 例子 |
|---|---|---|
| `@` | **声明**一个**新**变量 | `@ x int = 3` |
| `$` | **赋值**给一个**已有**变量 | `$ x = 5` |

```ling
= main() int
  @ x int = 3        # ← 新建 x
  $ x = 5            # ← 改已有的 x，合法
  ! io.println(x)    # 输出 5
  ^ 0
```

写错会看到：

```
翎:3: 未定义 'x'
    ← 因为你只写了 $ x = 3，却从没声明过 x
```

**记住一句话**：一个变量一生只 `@` 一次，之后都 `$`。

> 顺带：文件里只要有一个**逻辑行首**是 `^` `$` `\` `@` 四个标记之一（实现就认这四个，
> 不是全部十二个），
> 整个文件就按引线形式解析，块内**只认标记**。所以别在引线文件里混用 `var`/`if`/`let`。