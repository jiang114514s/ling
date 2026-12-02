# 翎 (Ling) v1.6.10 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.6.10-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.6.10/bin:$PATH LING_HOME=$PWD/ling-v1.6.10/rt
ling run ling-v1.6.10/examples/hello.ling
```

## v1.6.10 — 2026-09-20 「从键盘读输入：io.read_line / ask / ask_int」

**新增 · 程序终于能读用户输入了**

以前写猜数字游戏，程序还没等你输入就判你输错 —— 因为语言层根本没有输入函数，
只有输出。这一版补上：

* `io.read_line()` → 读一行（到 `\n` 为止，**返回不含换行符**）
* `io.ask(提示)` → 先打提示再读一行
* `io.ask_int(提示, 兜底值)` → 读一行当整数，不是数字就给兜底值（不崩）
* `io.eof()` → 输入是否已经结束；`io.reset_input()` → 重置输入状态

**设计 · 为什么 EOF 用空串而不是 null**

`str` 是值类型，返回不了 `null`（`json` 能返回 null 是因为它内部用 `*J` 指针）。
所以 `read_line` 读到结尾返回 **空串 `""`**，配 `io.eof()` 区分「用户敲了空行」
和「真的没有更多输入了」。写 `? 行 == null` 编译不过，编译器会告诉你类型不符。

**实现 · 五个后端都接了 `read_stdin`**

`linux`（`NR_read` fd=0）· `darwin`（`NR_read`=3）· `freebsd` · `windows`
（`GetStdHandle(-10)` + `ReadFile`）· `wrenos`（恒返回 0 = 输入结束，不留死循环）。
`io.ling` 里带 4 KB 缓冲，一次系统调用读满一块逐行切给调用者，连续调用很快。

**新增 · 示例 `samples/08-猜数字.ling`**

演示 `io.eof()` 与「非法输入」两条路径分开处理。

**修正 · `tests/run.sh` 不喂 stdin 会僵死整个沙盒（重要）**

测试程序现在可能读 stdin（`io.read_line` / `io.ask`），而 `run.sh` 只重定向了
stdout/stderr —— 程序在非交互 shell 里永久阻塞，PRoot 下连 `kill` 都杀不掉，
整个沙盒僵死（连 `echo` 都不响应）。
现在一律 `< /dev/null`；需要真输入的用例在旁边放 `<名字>.stdin.txt`（新增
`tests/input.ling` + `tests/input.expect.txt` + `tests/input.stdin.txt`）。
`scripts/cross_check.sh` 同样补上。

**修正 · `prove_direct.sh` 的假警报**

「编译器里不许调外部程序」那条检查用了裸 `grep`，把源码注释里
「execve 直接 EACCES」这种散文说明当成了调用。换成 `tools/scan_exec.py`：
先剥注释与字符串字面量再匹配（行号保持原样），并保留 `--run` 路径的豁免。

**顺带修好的两个真 bug**

* `rt/common/io.ling` 加了输入后需要 `import "mem"` / `"str"`；
  且**不能再定义 `type Head`**（`str` 已经定义过，重复定义报错）。
* `let IN_CAP` 而不是 `const` —— 顶层不允许 `const`。

---

