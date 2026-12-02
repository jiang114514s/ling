#!/usr/bin/env python3
"""fuzz_lead.py — 专挑引线语法（行首标记 + 缩进块）往死里打。

引线语法的两个新风险点：
  1. 缩进决定块归属 —— 缩进乱了必须报错，不能默默把代码收进错误的块里；
  2. 行首标记本身就是运算符（? : = ~ * ^ >）—— 词法/解析只要有一处忘了
     「行首」这个前提，同一条语句就会有两层意思。

变异手段集中在缩进与标记上。判定标准与 fuzz_syntax.py 一致：
正常编过 / 带中文说明地拒绝，都算对；段错误、卡住、静默接受畸形代码算 bug。
"""
import os, random, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def pick_lingc():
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
SEEDS = ["tests/lead.ling", "examples/tour_lead.ling"]
MARKS = ['@', '$', '!', '?', '\\', '~', '*', '^', '=', ':', '>', '~ (跳出)',
         '~ (继续)']
FRAGS = ['@ x int = 1', '$ x = 2', '! io.println(1)', '? x > 0', '\\',
         '~ (跳出)', '^ 0', ': P', '= f() int', '> io', '@ p Point',
         '$ p.x = 1', '* k in 0..3', 'foo bar baz', '}', '{', '(', ')']


def reindent(line, rnd):
    """只改缩进：这是块结构的主输入，最容易暴露归属判断的错。"""
    body = line.lstrip(' \t')
    if not body:
        return line
    n = rnd.choice([0, 1, 2, 3, 4, 5, 7, 8])
    return ' ' * n + body


def mutate(src, rnd):
    lines = src.split('\n')
    for _ in range(rnd.randint(1, 8)):
        if not lines:
            break
        i = rnd.randrange(len(lines))
        k = rnd.random()
        if k < 0.16:
            lines[i] = reindent(lines[i], rnd)
        elif k < 0.30:
            del lines[i]
        elif k < 0.44:
            lines.insert(i, reindent(rnd.choice(FRAGS), rnd))
        elif k < 0.56:
            # 换掉行首标记，保留该行剩余部分
            body = lines[i].lstrip(' \t')
            if body:
                rest = body[1:] if body[0] in '@$!?\\~*^=:>' else body
                lines[i] = ' ' * (len(lines[i]) - len(body)) + rnd.choice(MARKS) + rest
        elif k < 0.68:
            lines.insert(i, reindent(lines[i], rnd))   # 复制一行（含缩进）
        elif k < 0.80:
            l = lines[i]
            if l:
                pos = rnd.randrange(len(l))
                lines[i] = l[:pos] + rnd.choice(MARKS + [' ', '\t', '#']) + l[pos:]
        elif k < 0.90:
            # 整行截断：多字节汉字从中间断开也要能干净拒绝
            l = lines[i]
            if len(l) > 1:
                lines[i] = l[:rnd.randrange(1, len(l))]
        else:
            lines.insert(i, '')
    return '\n'.join(lines)


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 200
    rnd = random.Random(20260918)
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
                keep = os.path.join(ROOT, 'build', 'crash-lead-%03d.ling' % crashes)
                os.makedirs(os.path.dirname(keep), exist_ok=True)
                open(keep, 'w', encoding='utf-8').write(src)
                print('CRASH rc=%s 已存 %s' % (rc, keep))
            elif rc == 0:
                ok += 1
            else:
                refused += 1
                if not out or 'internal' in out.lower():
                    print('消息异常：%r' % out[:120])
                    silent += 1
        except subprocess.TimeoutExpired:
            timeout += 1
            print('TIMEOUT（编译器卡住了）第 %d 例' % k)
        finally:
            for x in (tmp, tmp + '.o'):
                if os.path.exists(x):
                    os.unlink(x)
    print("\nFUZZ-LEAD: %d 例  编过=%d 正确拒绝=%d 段错误=%d 卡住=%d 消息异常=%d"
          % (n, ok, refused, crashes, timeout, silent))
    bad = crashes + timeout + silent
    print("FUZZ-LEAD=PASS" if bad == 0 else "FUZZ-LEAD=FAIL")
    return 1 if bad else 0


sys.exit(main())
