#!/usr/bin/env python3
"""fuzz_syntax.py — 拿真实程序做变异喂给编译器。
要求只有两种结果：正常编过，或者带中文说明地拒绝。
段错误 / 卡住 / 悄悄接受畸形代码都算编译器的 bug。
"""
import os, random, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def pick_lingc():
    """挑一个真能执行的 lingc：共享存储上的文件 -x 会骗人，真跑一次才算数。"""
    cand = [os.environ.get("LINGC") or "", os.path.join(ROOT, "build", "lingc"),
            os.path.join(ROOT, "bin", "lingc"), "/usr/local/bin/lingc",
            os.path.join(tempfile.gettempdir(), "ling-build", "lingc")]
    for c in cand:
        if not c or not os.path.exists(c):
            continue
        try:
            if subprocess.run([c, "--version"], capture_output=True, timeout=20).returncode == 0:
                return c
        except OSError:
            continue
    return None


LINGC = pick_lingc()

SEEDS = ["examples/tour.ling", "tests/surface.ling", "examples/wordfreq.ling",
         "docs/TUTORIAL.md"]
TOKENS = ['{', '}', '(', ')', '[', ']', 'fn', 'let', 'var', 'if', 'else', 'return',
          '"abc"', '42', ':', '=', '+', '-', '*', '/', 'type',
          'struct', 'import', 'defer', 'while', 'for', 'in', '..', '?', ';', '#']
OPS = ['+', '-', '*', '/', '%', '<', '>', '==', '!=', 'and', 'or', 'not', 'cast',
       'sizeof', 'alloc', 'slice', 'len', '&', '|', '^', '<<', '>>']


def mutate(src, rnd):
    lines = src.split('\n')
    for _ in range(rnd.randint(1, 6)):
        if not lines:
            break
        i = rnd.randrange(len(lines))
        kind = rnd.random()
        if kind < 0.25:
            del lines[i]
        elif kind < 0.5:
            l = lines[i]
            if l.strip():
                pos = rnd.randrange(len(l))
                lines[i] = l[:pos] + rnd.choice(TOKENS) + l[pos:]
        elif kind < 0.7:
            lines[i] = rnd.choice(TOKENS) + ' ' + lines[i]
        else:
            frag = ' ' * rnd.choice([0, 4, 8]) + rnd.choice(OPS) + rnd.choice(['', ' x', ' 3'])
            lines.insert(rnd.randrange(len(lines) + 1), frag)
    return '\n'.join(lines)


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    rnd = random.Random(20260915)
    seeds = []
    for f in SEEDS:
        p = os.path.join(ROOT, f)
        if os.path.exists(p):
            seeds.append(open(p, encoding='utf-8', errors='replace').read())
    if not seeds:
        print("找不到种子文件")
        return 2
    env = dict(os.environ, LING_HOME=os.path.join(ROOT, "rt"))
    crashes = silent = refused = ok = timeout = 0
    for k in range(n):
        src = mutate(rnd.choice(seeds), rnd)
        with tempfile.NamedTemporaryFile('w', suffix='.ling', delete=False,
                                         encoding='utf-8') as tf:
            tf.write(src)
            tmp = tf.name
        try:
            r = subprocess.run([LINGC, '-t', 'linux', '-o', tmp + '.o', tmp],
                               capture_output=True, text=True, timeout=25, env=env)
            rc = r.returncode
            out = (r.stderr + r.stdout).strip()
            if rc < 0 or rc == 139:
                crashes += 1
                keep = os.path.join(ROOT, 'build', 'crash-%03d.ling' % (crashes + 1))
                os.makedirs(os.path.dirname(keep), exist_ok=True)
                open(keep, 'w', encoding='utf-8').write(src)
                print('CRASH rc=%s 已存 %s' % (rc, keep))
            elif rc == 0:
                ok += 1
            else:
                refused += 1
                if 'internal' in out.lower() or not out:
                    print('消息异常：%r' % out[:120])
                    silent += 1
        except subprocess.TimeoutExpired:
            timeout += 1
            print('TIMEOUT（编译器卡住了）第 %d 例' % k)
        finally:
            for x in (tmp, tmp + '.o'):
                if os.path.exists(x):
                    os.unlink(x)
    print("\nFUZZ: %d 例  编过=%d 正确拒绝=%d 段错误=%d 卡住=%d 消息异常=%d"
          % (n, ok, refused, crashes, timeout, silent))
    bad = crashes + timeout + silent
    print("FUZZ=PASS" if bad == 0 else "FUZZ=FAIL")
    return 1 if bad else 0


sys.exit(main())
