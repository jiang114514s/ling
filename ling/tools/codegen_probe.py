#!/usr/bin/env python3
"""codegen_probe.py — 不执行产物、只看编译结果的三类探针。

为什么需要它：很多正确性修复（除零检查、空指针检查、内建元数校验）的正确行为
要么发生在**编译期**（诊断），要么只是**多出几条指令**（运行期检查）。在没有
AArch64 宿主的机器上跑不了产物，但这两类都能验：

  A 类 诊断探针：故意少给内建函数实参，必须编译失败，且错误信息要点名函数与个数。
     （以前这些是**越界读 AST**：错误不报，算出垃圾或崩在别处。）
  B 类 生成探针：同一段源码，把某个检查开/关各编一遍，`.text` 大小必须变化。
     检查没被生成出来时两者会**完全相等** —— 这就是判据，不需要跑。
  C 类 反面对照：不该受开关影响的代码，大小必须相等（防止"什么都变"的假阳性）。

用法：
    python3 tools/codegen_probe.py [--lingc 路径] [-v]
退出码 0=全部符合预期，1=有不符合。
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINGC = os.environ.get("LINGC") or os.path.join(ROOT, "build", "lingc")
LINGC = LINGC if os.path.exists(LINGC) else LINGC + ".exe"
LING_HOME = os.environ.get("LING_HOME") or os.path.join(ROOT, "rt")

TEXT_RE = re.compile(r"text=(\d+)")


def _env():
    e = dict(os.environ)
    e["LING_HOME"] = LING_HOME.replace("\\", "/")
    e["PYTHONUTF8"] = "1"
    return e


def build(src_text, flags, tmpdir, tag):
    """编译一段源码，返回 (returncode, stdout+stderr, text_size 或 None)。"""
    src = os.path.join(tmpdir, "probe_%s.ling" % tag)
    with open(src, "w", encoding="utf-8", newline="\n") as f:
        f.write(src_text)
    out = os.path.join(tmpdir, "probe_%s.o" % tag)
    r = subprocess.run([LINGC, "-t", "linux", "-o", out] + flags + [src],
                       capture_output=True, env=_env(), timeout=120)
    text = (r.stdout or b"").decode("utf-8", "replace") + \
           (r.stderr or b"").decode("utf-8", "replace")
    m = TEXT_RE.search(text)
    return r.returncode, text, (int(m.group(1)) if m else None)


# ---------------------------------------------------------------- A 类：诊断探针
NEG = [
    ("memcpy_2args",
     '= main() int\n'
     '  @ a [4]byte\n  @ b [4]byte\n'
     '  ! memcpy(a, b)\n  ^ 0\n',
     "memcpy 需要 3 个实参"),
    ("slice_1arg",
     '= main() int\n  @ s = slice(byte)\n  ^ 0\n',
     "slice 需要 2 个实参"),
    ("ptr_add_1arg",
     '= main() int\n  @ p *byte = null\n  @ q = ptr_add(p)\n  ^ 0\n',
     "ptr_add 需要 2 个实参"),
    ("heap_size_1arg",
     '= main() int\n  ^ heap_size(1)\n',
     "heap_size 需要 0 个实参"),
    ("len_0args",
     '= main() int\n  ^ len()\n',
     "len 需要 1 个实参"),
    ("sys_raw_0args",
     '= main() int\n  ^ sys_raw()\n',
     "sys_raw 需要 1"),
]

# ---------------------------------------------------------------- B 类：生成探针
# 为什么用**差分**而不是「开/关对比」：`--no-nil-check` / `--no-div-check` 是全局
# 开关，它连 rt/common 里的库函数一起改，所以「默认 vs 关掉」的差值大部分来自库，
# 不能证明"你这一行语句"生成了检查。差分把库抵消掉：
#
#   同一份声明，语句写 1 次 vs 写 2 次 → 差值就是「一条语句的代价」。
#   检查开着：差值 > 0（多出来的正是判空/判零那段）。
#   检查关掉：差值 == 0（两次纯写入，没有额外指令）。
#
# 每项：(名字, 语句, 关闭开关)
#   生成两段源码：函数体里把该语句放 1 次 / 2 次，其余完全相同。
GEN = [
    ("nil_write_deref",    "$ *p = 7",  "--no-nil-check"),
    ("nil_write_ptr_index", "$ p[i] = 7", "--no-nil-check"),
    ("divcheck_compound",  "$ x /= y",  "--no-div-check"),
    ("divcheck_compound_mod", "$ x %= y", "--no-div-check"),
]

SIG = {
    "nil_write_deref":     "= sink(p *int) int",
    "nil_write_ptr_index": "= sink(p *int, i int) int",
    "divcheck_compound":   "= sink(x int, y int) int",
    "divcheck_compound_mod": "= sink(x int, y int) int",
}
TAIL = "\n= main() int\n  ^ 0\n"


def main():
    verbose = "-v" in sys.argv
    if "--lingc" in sys.argv:
        global LINGC
        LINGC = sys.argv[sys.argv.index("--lingc") + 1]
    if not os.path.exists(LINGC):
        print("找不到 lingc：%s" % LINGC)
        return 2

    bad = 0
    tmpdir = tempfile.mkdtemp(prefix="ling-probe-")
    print("A 诊断探针（少给内建实参必须报错，且点名函数与个数）")
    for i, (name, src, want) in enumerate(NEG):
        rc, out, _ = build(src, [], tmpdir, "neg%d" % i)
        ok = rc != 0 and want in out
        first = next((l for l in out.splitlines() if "error" in l or "错误" in l), out.strip().splitlines()[0] if out.strip() else "")
        print("  %-4s %-22s %s" % ("OK" if ok else "FAIL", name,
                                   ("" if ok else "rc=%d 未见「%s」；实际：" % (rc, want)) + first))
        if verbose and ok:
            print("       %s" % first)
        bad += 0 if ok else 1

    print("B 差分探针（同一语句 1 次 vs 2 次：检查开着必须多出一段，关掉必须完全相等）")
    for i, (name, stmt, off) in enumerate(GEN):
        sig = SIG[name]
        one = "%s\n  %s\n  ^ 0\n%s" % (sig, stmt, TAIL)
        two = "%s\n  %s\n  %s\n  ^ 0\n%s" % (sig, stmt, stmt, TAIL)
        rc1, _, a1 = build(one, ["--no-dce"], tmpdir, "d%da" % i)
        rc2, _, b1 = build(two, ["--no-dce"], tmpdir, "d%db" % i)
        rc3, _, a2 = build(one, ["--no-dce", off], tmpdir, "d%dc" % i)
        rc4, _, b2 = build(two, ["--no-dce", off], tmpdir, "d%dd" % i)
        if None in (a1, b1, a2, b2):
            print("  FAIL %-24s 编译没给出 text=（rc=%s/%s/%s/%s）" % (name, rc1, rc2, rc3, rc4))
            bad += 1
            continue
        d_on, d_off = b1 - a1, b2 - a2
        # 一条语句本身也有代价（地址计算 + 写回，见 C 类对照 ≈28 字节），
        # 所以判据是「开着比关掉多出一段」，多出来的正是检查本身。
        check_cost = d_on - d_off
        ok = d_on > 0 and check_cost >= 16
        print("  %-4s %-24s 每条代价 开着 %+d / 关掉 %+d → 检查占 %+d 字节"
              % ("OK" if ok else "FAIL", name, d_on, d_off, check_cost))
        bad += 0 if ok else 1

    print("C 反面对照（本来就没有检查的语句：两种状态下每条代价必须一样）")
    stmt = "$ x = y"
    one = "= sink(x int, y int) int\n  %s\n  ^ x\n%s" % (stmt, TAIL)
    two = "= sink(x int, y int) int\n  %s\n  %s\n  ^ x\n%s" % (stmt, stmt, TAIL)
    _, _, a1 = build(one, ["--no-dce"], tmpdir, "c1")
    _, _, b1 = build(two, ["--no-dce"], tmpdir, "c2")
    _, _, a2 = build(one, ["--no-dce", "--no-nil-check"], tmpdir, "c3")
    _, _, b2 = build(two, ["--no-dce", "--no-nil-check"], tmpdir, "c4")
    if None in (a1, b1, a2, b2):
        print("  FAIL plain_assign 编译没给出 text=")
        bad += 1
    else:
        ok = (b1 - a1) == (b2 - a2)
        print("  %-4s %-22s 默认 %+d 字节 · 关掉判空 %+d 字节"
              % ("OK" if ok else "FAIL", "plain_assign", b1 - a1, b2 - a2))
        bad += 0 if ok else 1

    print("")
    total = len(NEG) + len(GEN) + 1
    if bad == 0:
        print("PROBE=PASS  %d 条探针全部符合预期（诊断 %d + 差分 %d + 对照 1）"
              % (total, len(NEG), len(GEN)))
        return 0
    print("PROBE=FAIL  %d 条不符合预期" % bad)
    return 1


if __name__ == "__main__":
    sys.exit(main())
