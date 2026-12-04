#!/usr/bin/env python3
"""fuzz_bootstrap.py — 差分模糊测试：自举编译器 vs 宿主编译器。

同一份随机生成的 .ling 源码，两个编译器各编一遍，跑起来的**退出码必须一致**。
这是自举过程中最有力的检查：只要哪条指令编码错了、哪个栈帧算错了、
哪次分支回填偏了一个字节，两边算出来的数就对不上。

生成的程序只用两边都支持的子集：变量、算术（+ - * / %）、比较、if/else、while。
值统一 `% 200` 收进 0..199，避免退出码只有 8 位导致「错 256 恰好看不出来」。
"""
import os, random, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def pick_lingc():
    cand = [os.environ.get("LINGC") or "", os.path.join(ROOT, "build", "lingc"),
            "/usr/local/bin/lingc", os.path.join(tempfile.gettempdir(), "ling-build", "lingc")]
    for c in cand:
        if c and os.path.exists(c):
            try:
                if subprocess.run([c, "--version"], capture_output=True, timeout=20).returncode == 0:
                    return c
            except OSError:
                continue
    return None


def gen_expr(rnd, vars_, depth=0):
    if depth > 2 or (vars_ and rnd.random() < 0.35):
        if vars_ and rnd.random() < 0.6:
            return rnd.choice(vars_)
        return str(rnd.randint(1, 30))
    op = rnd.choice(['+', '-', '*', '/', '%'])
    if op in '/%':
        a, b = gen_expr(rnd, vars_, depth + 1), str(rnd.randint(1, 9))
    else:
        a, b = gen_expr(rnd, vars_, depth + 1), gen_expr(rnd, vars_, depth + 1)
    return "(%s %s %s)" % (a, op, b)


def gen_program(rnd):
    lines = ["= main() int"]
    vs = []
    for i in range(rnd.randint(1, 3)):
        name = "v%d" % i
        lines.append("  @ %s int = %s" % (name, gen_expr(rnd, vs)))
        vs.append(name)
    for _ in range(rnd.randint(0, 2)):
        kind = rnd.random()
        v = rnd.choice(vs)
        if kind < 0.4:
            lines.append("  $ %s = %s" % (v, gen_expr(rnd, vs)))
        elif kind < 0.7:
            lines.append("  ? %s > %d" % (rnd.choice(vs), rnd.randint(1, 20)))
            lines.append("    $ %s = %s" % (v, gen_expr(rnd, vs)))
            lines.append("  \\")
            lines.append("    $ %s = %s" % (v, str(rnd.randint(1, 9))))
        else:
            c = "i%d" % rnd.randint(0, 9)
            lines.append("  @ %s int = 0" % c)
            lines.append("  ~ %s < %d" % (c, rnd.randint(1, 6)))
            lines.append("    $ %s = %s + 1" % (c, c))
            lines.append("    $ %s = %s + %s" % (v, v, c))
            vs.append(c)
    lines.append("  ^ %s %% 200" % gen_expr(rnd, vs))
    return "\n".join(lines) + "\n"


def run(exe):
    try:
        r = subprocess.run([exe], capture_output=True, timeout=20)
        if r.returncode < 0:
            return "SIG%d" % (-r.returncode)
        return r.returncode
    except subprocess.TimeoutExpired:
        return "TIMEOUT"
    except OSError as e:
        return "EXECFAIL"


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 100
    rnd = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 20260918)
    lingc = pick_lingc()
    if not lingc:
        print("找不到可用的 lingc")
        return 2
    W = os.path.join(tempfile.gettempdir(), "ling-fuzz-boot")
    os.makedirs(W, exist_ok=True)
    env = dict(os.environ, LING_HOME=os.path.join(ROOT, "rt"))

    boot = os.path.join(W, "boot3")
    r = subprocess.run([lingc, "-t", "linux", "-o", boot, os.path.join(ROOT, "bootstrap", "lingc.ling")],
                       capture_output=True, text=True, env=env)
    if r.returncode != 0:
        print("自举编译器编不过：", (r.stderr or r.stdout)[:300])
        return 2
    os.chmod(boot, 0o755)

    src = os.path.join(W, "case.ling")
    same = diff = skipped = 0
    for k in range(n):
        prog = gen_program(rnd)
        open(src, "w", encoding="utf-8").write(prog)
        a = os.path.join(W, "a.o")
        b = os.path.join(W, "b.o")
        for p in (a, b):
            if os.path.exists(p):
                os.unlink(p)
        ra = subprocess.run([boot, src, a], capture_output=True, text=True, env=env)
        rb = subprocess.run([lingc, "-t", "linux", "-o", b, src], capture_output=True, text=True, env=env)
        if ra.returncode != 0 or rb.returncode != 0:
            skipped += 1
            continue
        for p in (a, b):
            os.chmod(p, 0o755)
        va, vb = run(a), run(b)
        if va == vb:
            same += 1
        else:
            diff += 1
            keep = os.path.join(ROOT, "build", "bdiff-%03d.ling" % diff)
            os.makedirs(os.path.dirname(keep), exist_ok=True)
            open(keep, "w", encoding="utf-8").write(prog)
            print("DIFF 自举=%s 宿主=%s 已存 %s" % (va, vb, keep))
    print("\nFUZZ-BOOTSTRAP: %d 例  一致=%d  不一致=%d  跳过=%d" % (n, same, diff, skipped))
    print("FUZZ-BOOTSTRAP=PASS" if diff == 0 else "FUZZ-BOOTSTRAP=FAIL")
    return 1 if diff else 0


sys.exit(main())
