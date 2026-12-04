#!/usr/bin/env python3
"""a64check.py — 在「跑不了 AArch64 的机器上」跑两类判定，都靠 tools/a64run.py。

模式一：--corpus（已知答案，守裁判本身）
    把 tests/*.ling 编成 linux 产物，用解释器跑，输出必须与 tests/*.expect.txt 逐字一致。
    这些期望值是人在真机（Android/Linux aarch64）上核对过的，所以这一关同时也是
    **解释器的正确性证据** —— 解释器要是算错一条指令，这里就会红。

模式二：--bootstrap（自举差分，这是真正的目标）
    同一份源码：
      A 宿主编译器 lingc 编 → 解释器跑 → 退出码 a
      B 自举编译器 bootstrap/lingc.ling（先用 lingc 编成 boot3）编 → 解释器跑 → 退出码 b
    要求 a == b。bootstrap/run.sh 在真机上做的事就是这个，只是它用真机执行。

用法：
    python3 tools/a64check.py --corpus
    python3 tools/a64check.py --bootstrap "build/bdiff-*.ling"
    python3 tools/a64check.py --bootstrap 目录/若干.ling --limit 20
退出码 0=全过，1=有差异，2=环境缺东西。
"""
import glob
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import a64run  # noqa: E402

LINGC = os.environ.get("LINGC") or os.path.join(ROOT, "build", "lingc")
# Windows 上 build/lingc 可能是仓库里带过来的 aarch64 可执行文件（跑不了），
# 真正能用的是 build/lingc.exe —— 先挑 .exe。
if sys.platform == "win32" and os.path.exists(LINGC + ".exe"):
    LINGC = LINGC + ".exe"
elif not os.path.exists(LINGC) and os.path.exists(LINGC + ".exe"):
    LINGC = LINGC + ".exe"
LING_HOME = os.environ.get("LING_HOME") or os.path.join(ROOT, "rt")
BOOT_SRC = os.path.join(ROOT, "bootstrap", "lingc.ling")


def env():
    e = dict(os.environ)
    e["LING_HOME"] = LING_HOME.replace("\\", "/")
    e["PYTHONUTF8"] = "1"
    return e


def compile_ling(src, out, extra=()):
    r = subprocess.run([LINGC, "-t", "linux", "-o", out] + list(extra) + [src],
                       capture_output=True, env=env(), timeout=300)
    return r.returncode, (r.stdout + r.stderr).decode("utf-8", "replace")


def run_out(path, args=(), stdin=b"", max_insn=20_000_000):
    try:
        code, cpu = a64run.run_elf(path, list(args), stdin=stdin, max_insn=max_insn)
        return code, bytes(cpu.stdout), None
    except RuntimeError as e:
        return None, b"", str(e)


def corpus():
    tests = os.path.join(ROOT, "tests")
    names = sorted(glob.glob(os.path.join(tests, "*.ling")))
    tmp = tempfile.mkdtemp(prefix="ling-corpus-")
    ok = bad = skip = 0
    for src in names:
        base = os.path.splitext(os.path.basename(src))[0]
        exp_path = os.path.join(tests, base + ".expect.txt")
        if not os.path.exists(exp_path):
            skip += 1
            continue
        stdin_path = os.path.join(tests, base + ".stdin.txt")
        stdin = open(stdin_path, "rb").read() if os.path.exists(stdin_path) else b""
        out = os.path.join(tmp, base + ".o")
        rc, msg = compile_ling(src, out)
        if rc != 0:
            print("  FAIL %-22s 编译失败：%s" % (base, msg.strip().splitlines()[:1]))
            bad += 1
            continue
        code, got, err = run_out(out, stdin=stdin)
        if err:
            print("  FAIL %-22s 解释器：%s" % (base, err))
            bad += 1
            continue
        want = open(exp_path, "rb").read()
        g = got.replace(b"\r\n", b"\n").rstrip(b"\n")
        w = want.replace(b"\r\n", b"\n").rstrip(b"\n")
        if g == w:
            print("  OK   %-22s 输出逐字一致（退出码 %d）" % (base, code))
            ok += 1
        else:
            print("  FAIL %-22s 输出不一致：got %d 字节 / want %d 字节"
                  % (base, len(g), len(w)))
            bad += 1
    print("")
    print("CORPUS: OK=%d FAIL=%d SKIP(无 expect)=%d" % (ok, bad, skip))
    return 1 if bad else 0


def build_boot3(tmp):
    out = os.path.join(tmp, "boot3")
    rc, msg = compile_ling(BOOT_SRC, out)
    if rc != 0:
        print("自举编译器编不过：%s" % msg.strip()[:400])
        return None
    return out


def bootstrap(pattern, limit=0, max_insn=50_000_000):
    tmp = tempfile.mkdtemp(prefix="ling-boot-")
    boot3 = build_boot3(tmp)
    if not boot3:
        return 2
    cases = sorted(glob.glob(pattern))
    if limit:
        cases = cases[:limit]
    if not cases:
        print("没有匹配到用例：%s" % pattern)
        return 2
    ok = bad = err = 0
    for src in cases:
        name = os.path.basename(src)
        a_out = os.path.join(tmp, "a_" + name + ".o")
        b_out = os.path.join(tmp, "b_" + name + ".o")
        rc, msg = compile_ling(src, a_out)
        if rc != 0:
            print("  SKIP %-24s 宿主编译器不接受（%s）" % (name, msg.strip().splitlines()[:1]))
            err += 1
            continue
        ca, _, ea = run_out(a_out, max_insn=max_insn)
        if ea:
            print("  SKIP %-24s 宿主产物在解释器里跑不动：%s" % (name, ea))
            err += 1
            continue
        # 自举编译器编同一份源码
        if os.path.exists(b_out):
            os.remove(b_out)
        cb, outb, eb = run_out(boot3, args=[src, b_out], max_insn=max_insn)
        if eb or not os.path.exists(b_out):
            print("  FAIL %-24s 自举编译器没产出（退出 %s）%s" % (name, cb, (eb or outb[:200])))
            bad += 1
            continue
        cc, _, ec = run_out(b_out, max_insn=max_insn)
        if ec:
            print("  FAIL %-24s 自举产物跑不动：%s" % (name, ec))
            bad += 1
            continue
        if ca == cc:
            print("  OK   %-24s 宿主=%d 自举=%d" % (name, ca, cc))
            ok += 1
        else:
            print("  FAIL %-24s 宿主=%d 自举=%d" % (name, ca, cc))
            bad += 1
    print("")
    print("BOOTSTRAP: OK=%d FAIL=%d SKIP=%d" % (ok, bad, err))
    return 1 if bad else 0


def main():
    if not os.path.exists(LINGC):
        print("找不到 lingc：%s（先跑 scripts/build_win.ps1）" % LINGC)
        return 2
    if "--corpus" in sys.argv:
        print("已知答案语料（解释器正确性 + 编译器回归）")
        return corpus()
    if "--bootstrap" in sys.argv:
        i = sys.argv.index("--bootstrap")
        pattern = sys.argv[i + 1] if i + 1 < len(sys.argv) else os.path.join(ROOT, "build", "bdiff-*.ling")
        limit = 0
        if "--limit" in sys.argv:
            limit = int(sys.argv[sys.argv.index("--limit") + 1])
        print("自举差分（宿主 vs 自举编译器，都在解释器里跑）")
        return bootstrap(pattern, limit)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
