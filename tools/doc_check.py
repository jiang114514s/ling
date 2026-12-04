#!/usr/bin/env python3
"""doc_check.py — 把 docs/*.md 里的翎代码块逐个编译。
文档里写的代码要是编不过，就等于文档在说谎：这里让它当场红。
用法：python3 tools/doc_check.py [目录...]   （默认 docs 与 README/CHANGELOG）
"""
import os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINGC = os.environ.get("LINGC") or os.path.join(ROOT, "build", "lingc")

def _can_run(p):
    """能否执行这个 lingc。挂载点（FUSE）没执行位时 subprocess 会抛
    PermissionError —— 要接住，不能让它炸掉整个门禁。"""
    try:
        return os.path.exists(p) and subprocess.run([p, "--version"], capture_output=True, timeout=10).returncode == 0
    except Exception:
        return False

if not _can_run(LINGC):
    cand = ["/usr/local/bin/lingc", os.path.join(tempfile.gettempdir(), "ling-build", "lingc")]
    for c in cand:
        if _can_run(c):
            LINGC = c
            break

PRELUDE = "\n".join([
    'import "io"', 'import "str"', 'import "math"', 'import "fs"', 'import "map"',
    'import "list"', 'import "sort"', 'import "json"', 'import "time"', 'import "rand"',
    'import "args"', 'import "env"', 'import "test"', 'import "path"', 'import "bytes"',
    'import "fmt"', 'import "utf8"',
])

LANG_HINT = re.compile(r'(^|\n)\s*(import "|fn |var |let |io\.(print|println))'
                       r'|(^|\n)(> [A-Za-z_]|: [A-Za-z_]|= [A-Za-z_]|@ [A-Za-z_])'
                       r'|(^|\n)[ \t]+(\$ |! |\? |\\ |~ |\* |\^ )')
FENCE = re.compile(r'^```([a-zA-Z]*)\n(.*?)\n^```', re.S | re.M)
SKIP_LANGS = {"sh", "shell", "bash", "text", "console", "py", "python", "c", "json", "diff", "output"}
MUST_LANGS = {"ling", "lingual"}   # 标了 ```ling 的一定编

LEAD_TOP = re.compile(r'^(> \S|: \S|= \S|@ \S)')

def hoist_lead(body):
    """引线语法块：整块原样送进编译器。
    没写 `= main` 就补一个空的 —— 编译器要求可执行文件有入口，
    文档片段因此也能被这一个门禁盯住。"""
    if re.search(r'(?m)^= main\b', body):
        return body
    return body.rstrip('\n') + '\n\n= main() int\n  ^ 0\n'


def hoist(body):
    """把代码块拆成「顶层部分 + 语句部分」：
    import / type ... = struct {...} / fn 名字(...) ... {...} 按大括号配平整块提到顶层，
    剩下的语句塞进一个 main 里 —— 这样文档里既可以写片段也可以写整文件。
    引线语法（行首标记 + 缩进块）有自己的顶层规则，走 hoist_lead。"""
    if LEAD_TOP.search(body) and 'fn ' not in body and 'import ' not in body:
        return hoist_lead(body)
    lines = body.split('\n')
    top, mid = [], []
    i = 0
    while i < len(lines):
        l = lines[i]
        has_fn = re.search(r'(?m)^(fn |type \S+ = struct|函数 |类型 \S+ = 结构)', body)
        # 同时认 ASCII 和中文关键字（中文括号 （）可与圆括号混用）
        m = re.match(r'^(import\s|引入\s|type\s+\S+\s*=\s*struct|类型\s+\S+\s*=\s*结构|fn\s+\S+[()（）]|函数\s+\S+[()（）])', l)
        if not m and has_fn and re.match(r'^(let|var|设|可变)\s+\w+[^{]*$', l) and '{' not in l:
            top.append(l); i += 1; continue
        if m:
            depth = l.count('{') - l.count('}') + l.count('（') - l.count('）')
            buf = [l]
            i += 1
            while i < len(lines) and depth > 0:
                buf.append(lines[i])
                depth += lines[i].count('{') - lines[i].count('}') + lines[i].count('（') - lines[i].count('）')
                i += 1
            top.extend(buf)
            continue
        mid.append(l)
        i += 1
    own_imports = {t for t in top if t.startswith('import ')}
    names = {t.split('"')[1] for t in own_imports if '"' in t}
    prelude = [x for x in PRELUDE.split('\n')
               if x.split('"')[1] not in names]
    out = prelude + list(top)
    body_lines = [l for l in mid if l.strip() != '']
    if body_lines:
        out.append('fn main() -> int {')
        out += ['    ' + l for l in body_lines]
        out.append('    return 0')
        out.append('}')
    elif not any(l.startswith('fn main') for l in out):
        out.append('fn main() -> int { return 0 }')
    return '\n'.join(out)


def targets(files):
    out = []
    for f in files:
        if os.path.isdir(f):
            for n in sorted(os.listdir(f)):
                if n.endswith(".md"):
                    out.append(os.path.join(f, n))
        elif f.endswith(".md"):
            out.append(f)
    return out

def check(path):
    text = open(path, encoding="utf-8").read()
    n = bad = 0
    for idx, m in enumerate(FENCE.finditer(text)):
        lang, body = m.group(1).lower(), m.group(2)
        if lang in SKIP_LANGS:
            continue
        # 如果没有标记语言但有翎关键字，才当 ling 编；已标记的只编 ling/lingual
        if lang and lang not in MUST_LANGS:
            continue
        if not lang and not LANG_HINT.search(body):
            continue
        n += 1
        src = hoist(body)
        tag = "%s#%d" % (os.path.basename(path), text[:m.start()].count("\n") + 1)
        with tempfile.NamedTemporaryFile("w", suffix=".ling", delete=False, encoding="utf-8") as tf:
            tf.write(src + "\n")
            tmp = tf.name
        r = subprocess.run([LINGC, "-t", "linux", "-o", tmp + ".o", tmp],
                           capture_output=True, text=True,
                           env=dict(os.environ, LING_HOME=os.path.join(ROOT, "rt")))
        if r.returncode != 0:
            bad += 1
            msg = (r.stderr or r.stdout).strip().split("\n")[0]
            print("FAIL %s  %s" % (tag, msg[:150]))
        os.unlink(tmp)
        if os.path.exists(tmp + ".o"):
            os.unlink(tmp + ".o")
    return n, bad

files = sys.argv[1:] or [os.path.join(ROOT, "docs"), os.path.join(ROOT, "README.md"),
                         os.path.join(ROOT, "CHANGELOG.md"), os.path.join(ROOT, "examples")]
total = fails = 0
for f in targets(files):
    n, bad = check(f)
    total += n
    fails += bad
    if n:
        print("  %-24s 翎代码块 %d 个，失败 %d" % (os.path.basename(f), n, bad))
print("DOC: 共 %d 个代码块，%d 个编不过" % (total, fails))
print("DOC=PASS" if fails == 0 else "DOC=FAIL")
sys.exit(1 if fails else 0)
