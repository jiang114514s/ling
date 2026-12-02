# 语言 · 翎 (Ling)

自研编程语言与它的完整工具链。**整条编译链路里没有第二种语言**：
`.ling 源码 → AArch64 机器码 → 可执行文件`，不经 C、不经汇编器、不经链接器。

## 这个文件夹里有什么

```
ling/        完整的源码（v1.7.0）—— 编译器、运行时库、文档、测试、工具全在里面
  src/lingc.c      编译器单文件：词法 / 语法 / 类型 / 代码生成 / 指令编码 / 容器写出
  bootstrap/       自举：用翎写的编译器（现在能生成机器码、编译一个算术子集）
  rt/common/*.ling 运行时库 —— 分配器、字符串、UTF-8、列表、排序、哈希表、
                   JSON、格式化…… 全是翎自己写的
  rt/<系统>/sys.ling  唯一的系统依赖：每个系统几十行「裸系统调用」胶水
  bin/ling         CLI 入口
  docs/            GUIDE（上手）· TUTORIAL（17 课）· SPEC（规范）· ABI（适配）
                   PIPELINE（从源码到机器码，含自证方法）· ROADMAP（还没做什么）
  examples/        示例：tour.ling、tour_cn.ling（中文）、tour_lead.ling（引线形式）
  tests/           跨系统逐字比对、边界探针、诊断路径
  tools/           prove_direct.sh（自证直出机器码）· enc_check.py（编码对照 GNU as）
                   bin_check.py · api_check.py · doc_check.py · fuzz_*.py
releases/    各版本的成品包 + 发布说明 + SHA256 校验和
```

## 自举（正在做的事）

`.ling → 机器码` 这条路上没有第二种语言；现在要把**编译器本身**也从 C 换成翎。
`bootstrap/lingc.ling` 已经在用翎拼 AArch64 指令、写 ELF、编译一个算术子集：

```sh
sh bootstrap/run.sh                                  # 26 条用例，两版编译器各编一遍比退出码
ling run bootstrap/lingc.ling 用例.ling 产物          # 用翎写的编译器编 .ling
```

进度与路线图见 `ling/bootstrap/README.md`。目标是不动点：两个编译器互相编，
产物逐字节一致。

## 自己验一遍「是不是真的直出机器码」

```sh
cd ling && sh tools/prove_direct.sh
```

它把 `lingc` 单独拷进空目录、清空环境变量与 `PATH`，如果编译器偷偷去调
`gcc`/`as`/`ld`，这一步必然失败。输出 `DIRECT=PASS` 就说明没有。

## 怎么用

```sh
# 装到 PATH（这个挂载点没有执行位，二进制必须装出来才能跑）
cd ling && sh scripts/install.sh

ling run examples/hello.ling          # 编译 + 本机直接跑
lingc -t wrenos -o a.wren.o a.ling    # 给自研 WrenOS 编（QEMU 里 EL0 用户态跑）
lingc -t darwin  -o a.macho  a.ling   # 给 macOS/ARM64 编
lingc -t windows -o a.exe    a.ling   # 给 Windows/ARM64 编
ling test                             # 全量回归
```

## 引线形式（v1.4 起）

每个逻辑行以**一个标点**开头，标点就是这行的角色；块靠缩进。
只用标准键盘字符，没有箭头、没有生僻符号。

| `>` 引入 | `:` 类型 | `=` 函数 | `@` 声明 | `$` 赋值 | `!` 调用 |
|---|---|---|---|---|---|
| `^` 返回 | `?` 条件 | `\` 否则 | `~` 循环 / `~ (跳出)` | `*` 遍历 | `#` 注释 |

```ling
> io

= fib(n int) int
  ? n < 2
    ^ n
  ^ fib(n - 1) + fib(n - 2)

= main() int
  * k in 0..8
    ! io.println(fib(k))
  ^ 0
```

标记**只在逻辑行首**有专义 —— 行中的 `* ~ > ? : = ^` 还是运算符，
所以中文形式、ASCII 形式、引线形式可以混着写，**v1.0 的代码一个字都不用改**。
