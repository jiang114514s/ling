#!/usr/bin/env python3
"""tools/bootstrap_diff.py — Windows 上等价于 bootstrap/run.sh 的自举差分回归。

链路（和 run.sh 完全一致）：

  1. 宿主编译器 build/lingc.exe 把 bootstrap/lingc.ling 编成 boot3；
  2. 每条固定用例各编两遍 —— boot3 一份、宿主 lingc 一份；
  3. 两个产物**都真跑**，退出码必须一致。

run.sh 是 sh + chmod + 直接执行 ELF，Windows 上跑不了；这里把「直接执行」
换成内嵌的 AArch64 运行器（自动探测，见 RUNNERS）。

为什么不写死期望值：对比能同时抓住两边的错，随机程序也能自动验
（见 tools/fuzz_bootstrap.py）。这里只做固定用例的那一半。

用法::

    python tools/bootstrap_diff.py                 # 全部用例
    python tools/bootstrap_diff.py --case cmpret   # 只跑一条
    python tools/bootstrap_diff.py --keep          # 保留 tmp/bootstrap_diff/
    python tools/bootstrap_diff.py --boot3 tmp/boot3   # 复用已编好的 boot3
    python tools/bootstrap_diff.py --verbose       # 打两边编译器的完整输出
    python tools/bootstrap_diff.py --list          # 只列用例名
    python tools/bootstrap_diff.py --runner a64run # 指定运行器

结论行（给别的脚本调用，退出码 0=PASS / 1=FAIL）::

    BOOTDIFF=PASS 15/15
    BOOTDIFF=PASS 14/15 (known-fail 1)

KNOWN-FAIL 是「自举编译器本就不支持该特性」的用例：它们**不从名单里删掉**，
而是单独计数并打出 boot3 的报错首行 —— 这份名单本身就是进度信息。
不在 KNOWN_FAIL_EXPECTED 里的失败一律算 FAIL（新坏掉的东西不能被当成已知问题藏起来）。
"""

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORK = ROOT / "tmp" / "bootstrap_diff"


# --------------------------------------------------------------------------
# 用例：名字 → 源码。第一条是「最小冒烟」，后面按语言特性排。
# 源码一律用引线形式（和 run.sh 的 c 名字 '源码' 同一套写法）。
# --------------------------------------------------------------------------
CASES = [
    # 算术：加减乘除的优先级
    ("arith", """\
= main() int
  ^ 2 + 3 * 4 - 10 / 5
"""),
    # 括号改变结合顺序
    ("paren", """\
= main() int
  ^ (2 + 3) * (10 - 4) / 2 - 1
"""),
    # 一元负号
    ("unary", """\
= main() int
  ^ -5 + 100 / 4
"""),
    # 取余（宿主/自举都栽过：msub 的操作数方向）
    ("mod", """\
= main() int
  ^ 47 % 5
"""),
    # 局部变量与赋值（同一个槽反复写）
    ("vars", """\
= main() int
  @ a int = 10
  @ b int = 32
  $ a = a + b
  $ b = b - a
  ^ a + b * 2
"""),
    # 递归
    ("fib", """\
= fib(n int) int
  ? n < 2
    ^ n
  ^ fib(n - 1) + fib(n - 2)

= main() int
  ^ fib(10)
"""),
    # while
    ("while", """\
= main() int
  @ i int = 0
  @ s int = 0
  ~ i < 10
    $ s = s + i
    $ i = i + 1
  ^ s
"""),
    # 嵌套循环 + 跳出
    ("nested", """\
= main() int
  @ i int = 0
  @ s int = 0
  ~ i < 5
    @ j int = 0
    ~ j < 5
      $ j = j + 1
      ? j == 3
        ~ (跳出)
      $ s = s + 1
    $ i = i + 1
  ^ s
"""),
    # if / else-if / else 链
    ("ifchain", """\
= main() int
  @ x int = 3
  ? x > 5
    ^ 1
  \\ x > 2
    ^ 2
  \\
    ^ 3
"""),
    # and / or / not（强类型：两侧必须是比较式）
    ("boolops", """\
= main() int
  @ a int = 3
  @ b int = 4
  @ r int = 0
  ? a > 2 and b > 3
    $ r = r + 1
  ? a > 99 or b > 3
    $ r = r + 2
  ? not (a == b)
    $ r = r + 4
  ^ r
"""),
    # 比较当返回值（README 第 16 条：以前会把 `> 0` 当成下一条语句）
    ("cmpret", """\
= side(x int) int
  ^ x > 0

= main() int
  @ r int = 0
  ? side(3) == 1
    $ r = r + 10
  ? side(-3) == 0
    $ r = r + 20
  ^ r
"""),
    # 结构体声明 + 字段读写（只在**不执行**的分支里：解引用不发生，但码必须生成对）
    # 真跑字段读写要 mem.alloc，而自举产物的 `> 引入` 还不链接 → 见 README 的硬边界。
    ("struct_decl", """\
: P
  a int
  b int

= main() int
  @ p *P = null
  ? 1 == 2
    $ p.a = 5
    $ p.b = 7
    ^ p.a + p.b
  ^ 33
"""),
    # 字符串字面量进产物（传参，不执行库调用 —— 库里链不上）
    ("strlit", """\
= sink(x str) int
  ^ 0

= main() int
  ! sink("abc")
  ! sink("翎语言")
  ^ 5
"""),
    # 全局变量（常量初值）：自举编译器第四步剩下的缺口之一
    ("globals", """\
@ GA int = 7
@ GB int = 5

= helper(n int) int
  ^ n * GA + GB

= main() int
  ^ helper(3) % 200
"""),
    # 全局变量初值**不是常量**：自举编译器当前明确的缺口（它自己源码里
    # `@ g_code *bytes.Buf` 这类全局就是卡在这句报错上 —— boot3 编自己时
    # 第一句报错正是「全局变量的初值这一版只认常量」）。
    # 宿主编得过、跑得出 3；boot3 编不过 → 登记为 KNOWN-FAIL，不从名单里删。
    ("glob_init", """\
> bytes

@ G *bytes.Buf = bytes.new(16)

= main() int
  ^ 3
"""),
    # 多参数（≤4）与实参求值顺序
    ("args4", """\
= mix3(a int, b int, c int) int
  ^ a * 100 + b * 10 + c

= mix4(a int, b int, c int, d int) int
  ^ a - b + c * d

= main() int
  ^ mix3(1, 2, 3) % 200 + mix4(9, 4, 3, 2)
"""),
]

NAMES = [n for n, _ in CASES]

# 已知自举编译器编不过的用例：名字 → 为什么。
# 这里空着表示「当前一条都没有」；一旦某条真的编不过，就该把它记在这里，
# 而不是从 CASES 里删掉。
KNOWN_FAIL_EXPECTED = {
    # 实测：boot3 报「全局变量的初值这一版只认常量（整数、true/false/null）」，
    # 宿主 lingc 编得过、产物跑出 3。这正是 boot3 编自己时撞上的第一堵墙。
    "glob_init": "全局变量初值只认常量（整数/true/false/null），指针与库调用初值不支持",
}


# --------------------------------------------------------------------------
# AArch64 运行器自动探测
# --------------------------------------------------------------------------
class Runner:
    """把一个 AArch64 ELF 跑起来，返回退出码。"""

    def __init__(self, kind, argv_prefix, product_flag=None):
        self.kind = kind
        self.argv_prefix = list(argv_prefix)   # [exe, ...] 或 [python, a64run.py]
        self.product_flag = product_flag       # 例如 ling.exe 的 "x"

    def argv(self, product, args=()):
        a = self.argv_prefix + ([self.product_flag] if self.product_flag else [])
        return a + [str(product)] + [str(x) for x in args]

    def run(self, product, args=(), timeout=600):
        p = subprocess.run(self.argv(product, args), cwd=str(ROOT),
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=timeout)
        return p.returncode, p.stdout, p.stderr


def _py_exe():
    return Path(sys.executable)


def _probe(runner, probe_elf, want=42):
    """真跑一遍探测产物，退出码对得上才算这个运行器可用。"""
    try:
        rc, _, _ = runner.run(probe_elf, timeout=300)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return rc == want


def candidates():
    """候选运行器，按优先级排。

    1. build/ling.exe x 产物   —— 内嵌 C 解释器，最快（别的 agent 正在加 x 子命令）
    2. build/a64vm.exe 产物    —— 原生 AArch64 小 VM（实测与 a64run.py 产物逐字节一致）
    3. tools/a64run.py 产物    —— Python 参考解释器，慢但确定
    """
    py = _py_exe()
    return [
        Runner("ling-x", [str(ROOT / "build" / "ling.exe")], product_flag="x"),
        Runner("a64vm", [str(ROOT / "build" / "a64vm.exe")]),
        Runner("a64run", [str(py), str(ROOT / "tools" / "a64run.py")]),
    ]


def detect_runner(lingc, workdir, forced=None, verbose=False):
    # 探测用的产物：宿主编一个 `^ 42`，几毫秒的事，但能一次看清 x 子命令有没有真的可用。
    src = workdir / "_probe.ling"
    out = workdir / "_probe.elf"
    _write(src, "= main() int\n  ^ 42\n")
    rc, o, e = lingc_compile(lingc, src, out)
    if rc != 0 or not out.exists():
        fail_lingc("探测产物编不出来（宿主 lingc 本身有问题）", rc, o, e)

    cands = candidates()
    if forced:
        want = {"ling-x": "ling-x", "lingx": "ling-x", "a64vm": "a64vm",
                "a64run": "a64run"}.get(forced.strip().lower())
        if not want:
            fail("--runner 只认 ling-x / a64vm / a64run，给的是 %r" % forced)
        cands = [c for c in cands if c.kind == want]

    for c in cands:
        if not Path(c.argv_prefix[0]).exists():
            if verbose:
                print("  [runner] %-7s 跳过：%s 不存在" % (c.kind, c.argv_prefix[0]))
            continue
        if _probe(c, out):
            if verbose:
                print("  [runner] 选中 %s" % c.kind)
            return c
        if verbose:
            print("  [runner] %-7s 不可用（探测产物退出码不是 42）" % c.kind)
    fail("没有可用的 AArch64 运行器：ling.exe x / a64vm.exe / tools/a64run.py 全试过了")


# --------------------------------------------------------------------------
# 小工具
# --------------------------------------------------------------------------
def fail(msg):
    sys.stdout.flush()
    print("BOOTDIFF=FAIL 0/0")
    print("错误：%s" % msg, file=sys.stderr)
    sys.exit(1)


def fail_lingc(msg, rc, out, err):
    fail("%s（退出码 %s）\n%s%s" % (msg, rc,
                                   out.decode("utf-8", "replace"),
                                   err.decode("utf-8", "replace")))


def _write(path, text):
    path.write_text(text, encoding="utf-8", newline="\n")


def first_line(data):
    s = data.decode("utf-8", "replace").strip()
    if not s:
        return "(无输出)"
    return s.splitlines()[0].strip()


def lingc_compile(lingc, src, out):
    p = subprocess.run([str(lingc), "-t", "linux", "-o", str(out), str(src)],
                       cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.returncode, p.stdout, p.stderr


# --------------------------------------------------------------------------
def main(argv=None):
    # 被别的脚本吞走输出时（非 tty），按 UTF-8 写：Windows 下管道默认走 ANSI 代码页，
    # 中文会变乱码，而结论行是要给机器解析的，不能赌代码页。
    if not sys.stdout.isatty():
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
            sys.stderr.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass

    ap = argparse.ArgumentParser(
        description="自举差分回归（bootstrap/run.sh 的 Windows 等价物）")
    ap.add_argument("--case", help="只跑这一条用例")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    ap.add_argument("--boot3", metavar="PATH", help="复用已编好的自举编译器")
    ap.add_argument("--verbose", "-v", action="store_true", help="打两边的完整输出")
    ap.add_argument("--list", action="store_true", help="只列用例名")
    ap.add_argument("--runner", help="强制运行器：ling-x / a64vm / a64run")
    ap.add_argument("--lingc", default=str(ROOT / "build" / "lingc.exe"), help="宿主编译器路径")
    a = ap.parse_args(argv)

    if a.list:
        for n in NAMES:
            tag = " (known-fail)" if n in KNOWN_FAIL_EXPECTED else ""
            print(n + tag)
        return 0

    lingc = Path(a.lingc)
    if not lingc.exists():
        fail("宿主编译器不存在：%s" % lingc)
    # 先确认 --boot3 在，再清工作目录 —— 否则「复用上次 --keep 留下的产物」会被
    # 清目录这步自己干掉，报出来的错还驴唇不对马嘴。
    reuse = Path(a.boot3).resolve() if a.boot3 else None
    if reuse is not None and not reuse.exists():
        fail("--boot3 给的路径不存在：%s" % reuse)

    if WORK.exists():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True, exist_ok=True)

    verbose = a.verbose
    print("[1/3] 宿主 lingc 编译自举编译器")
    if reuse is not None:
        boot3 = reuse
        print("      复用 %s（%d 字节）" % (boot3, boot3.stat().st_size))
    else:
        boot3 = WORK / "boot3.elf"
        rc, o, e = lingc_compile(lingc, ROOT / "bootstrap" / "lingc.ling", boot3)
        if rc != 0 or not boot3.exists():
            # 这一层挂了就没有任何用例可谈：编译器输出整段打出来（不靠 --verbose）。
            print("      FAIL 自举编译器本身编不过：%s" % first_line(o + e))
            text = (o + e).decode("utf-8", "replace").rstrip()
            if text:
                for line in text.splitlines():
                    print("      | " + line)
            print("BOOTDIFF=FAIL 0/0")
            return 1
        print("      boot3 = %s（%d 字节）" % (boot3, boot3.stat().st_size))

    runner = detect_runner(lingc, WORK, forced=a.runner, verbose=verbose)
    print("      运行器 = %s" % runner.kind)

    todo = CASES
    if a.case:
        todo = [c for c in CASES if c[0] == a.case]
        if not todo:
            fail("没有这条用例：%s（--list 看全部）" % a.case)

    print("[2/3] 固定用例：boot3 vs 宿主，退出码必须一致")
    passed = failed = known = 0
    rows = []
    boot3_errs = []          # boot3 编译失败的首行，用来判断「是整个 boot3 坏了」还是单条用例
    cases_dir = WORK / "cases"
    cases_dir.mkdir(exist_ok=True)

    for name, source in todo:
        src = cases_dir / (name + ".ling")
        _write(src, source)
        boot_out = cases_dir / (name + ".boot")
        host_out = cases_dir / (name + ".host")
        boot_out.unlink(missing_ok=True)
        host_out.unlink(missing_ok=True)

        # 1) boot3 编
        rc_b, ob, eb = runner.run(boot3, [src, boot_out])
        if rc_b != 0 or not boot_out.exists():
            reason = first_line(ob + eb) if (ob + eb).strip() else "退出码 %s，产物没生成" % rc_b
            boot3_errs.append(reason)
            if name in KNOWN_FAIL_EXPECTED:
                # 双重确认：宿主编译器必须能编过，否则这条用例本身就是坏的。
                rc_h, oh, eh = lingc_compile(lingc, src, host_out)
                if rc_h != 0 or not host_out.exists():
                    rows.append((name, "FAIL", "宿主也编不过：%s" % first_line(oh + eh)))
                    failed += 1
                else:
                    rows.append((name, "KNOWN-FAIL", reason))
                    known += 1
                continue
            rows.append((name, "FAIL", "boot3 编不过（未登记的失败）：%s" % reason))
            failed += 1
            continue

        # 2) 宿主 lingc 编
        rc_h, oh, eh = lingc_compile(lingc, src, host_out)
        if rc_h != 0 or not host_out.exists():
            rows.append((name, "FAIL", "宿主 lingc 编不过：%s" % first_line(oh + eh)))
            failed += 1
            continue

        # 3) 两边都真跑
        try:
            rb, _, eb2 = runner.run(boot_out)
        except subprocess.TimeoutExpired:
            rows.append((name, "FAIL", "boot3 产物跑不出结果（超时）"))
            failed += 1
            continue
        try:
            rh, _, eh2 = runner.run(host_out)
        except subprocess.TimeoutExpired:
            rows.append((name, "FAIL", "宿主产物跑不出结果（超时）"))
            failed += 1
            continue

        if rb != rh:
            rows.append((name, "FAIL", "boot3=%d 宿主=%d" % (rb, rh)))
            failed += 1
        else:
            rows.append((name, "PASS", str(rb)))
            passed += 1

    # ---- 报告 ----
    width = max(len(n) for n, _, _ in rows) if rows else 8
    for name, status, detail in rows:
        print("      %-9s %-*s %s" % (status, width, name, detail))
    if verbose:
        print("      临时目录：%s" % WORK)

    total = len(todo)
    # 整块红的时候先说清是哪一层坏的：所有用例都栽在同一句 boot3 报错上，
    # 那不是 15 条用例各有各的问题，是自举编译器本身不能用了（实测踩过：
    # lingc.ling 改到一半时 boot3 对任何输入都 panic 在 list.grow 的 mem.alloc）。
    if (total >= 3 and failed == total and len(boot3_errs) == total
            and len(set(boot3_errs)) == 1):
        print("      注意：全部 %d 条都栽在 boot3 的同一句报错上 ——" % total)
        print("            %s" % boot3_errs[0])
        print("            这更像 boot3（bootstrap/lingc.ling 编出来的那个）本身坏了，"
              "不是每条用例各有问题。")

    print("[3/3] 结论")
    tail = " (known-fail %d)" % known if known else ""
    if failed:
        print("BOOTDIFF=FAIL %d/%d%s" % (passed, total, tail))
        return 1
    print("BOOTDIFF=PASS %d/%d%s" % (passed, total, tail))

    # 反向提醒：登记成 known-fail 但这次编过去了 → 名单该更新了（不算失败）。
    stale = [n for n, _ in CASES
             if n in KNOWN_FAIL_EXPECTED and any(r[0] == n and r[1] == "PASS" for r in rows)]
    if stale:
        print("提示：%s 已经能编过了，KNOWN_FAIL_EXPECTED 可以删掉。" % ", ".join(stale))

    if not a.keep:
        for f in WORK.glob("*"):
            if f.is_file():
                f.unlink(missing_ok=True)
        for d in ("cases",):
            shutil.rmtree(WORK / d, ignore_errors=True)
        try:
            WORK.rmdir()
        except OSError:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
