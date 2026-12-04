#!/usr/bin/env python3
"""ling — 翎的统一入口（像 `python x.py` 那样用）。

用法（和 Python 的命令行体验对齐）：

    ling                        进入交互式（REPL）
    ling run 文件.ling [参数…]   编译并运行
    ling 文件.ling [参数…]       同上（省掉 run）
    ling build 文件.ling [-t 目标] [-o 产物]   只编译
    ling targets                列出可编的目标
    ling test                   跑一遍已知答案语料（自检环境是否完好）
    ling version / --version
    ling enc                    打印机器码编码表（编码器自测）

「运行」是怎么实现的：这台机器（x86-64）执行不了 AArch64 产物，所以
`ling run` 先用 lingc 把源码编成目标 ELF/PE，再交给 `tools/a64run.py`
（只认 lingc 代码生成形状的迷你 AArch64 解释器）执行。产物本身是真的机器码，
不是另一套解释器语义 —— 所以同一份源码编给 linux / darwin / windows / freebsd
都能在这台机器上跑起来验证。
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def _is_frozen():
    return getattr(sys, "frozen", False)


def _search_dirs():
    """按「安装形态」列出候选根目录：发行包 / 仓库开发态 / 环境变量。"""
    cands = []
    if os.environ.get("LING_ROOT"):
        cands.append(os.environ["LING_ROOT"])
    if _is_frozen():
        exe_dir = os.path.dirname(sys.executable)
        cands += [exe_dir, os.path.dirname(exe_dir)]
    cands += [HERE, os.path.dirname(HERE), os.path.dirname(os.path.dirname(HERE))]
    return [c for c in cands if c and os.path.isdir(c)]


def find_root():
    """找一个既有 rt/ 又有 tools/a64run.py 的根（发行包里是 <根>/rt 与 <根>/lib）。"""
    for d in _search_dirs():
        for rt in (os.path.join(d, "rt"), os.path.join(d, "lib", "rt")):
            if os.path.isdir(rt):
                return d
    return None


def find_home():
    env = os.environ.get("LING_HOME")
    if env and os.path.isdir(env):
        return env
    root = find_root()
    if root:
        for rt in (os.path.join(root, "rt"), os.path.join(root, "lib", "rt")):
            if os.path.isdir(rt):
                return rt
    return None


def find_lingc():
    if os.environ.get("LINGC") and os.path.exists(os.environ["LINGC"]):
        return os.environ["LINGC"]
    names = ["lingc.exe", "lingc"] if os.name == "nt" else ["lingc", "lingc.exe"]
    roots = _search_dirs()
    for d in roots:
        for sub in ("bin", "build", "", os.path.join("..", "build")):
            for n in names:
                p = os.path.normpath(os.path.join(d, sub, n))
                if os.path.exists(p):
                    return p
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def find_vm():
    """找 tools/a64run.py；打包成 exe 后它在 _MEIPASS/tools 里。"""
    cands = []
    meipass = getattr(sys, "_MEIPASS", None)
    if meipass:
        cands += [os.path.join(meipass, "tools"), os.path.join(meipass, "lib")]
    for d in _search_dirs():
        cands += [os.path.join(d, "tools"), os.path.join(d, "lib")]
    for d in cands:
        p = os.path.join(d, "a64run.py")
        if os.path.exists(p):
            if d not in sys.path:
                sys.path.insert(0, d)
            return True
    return False


def env_for_child(home):
    e = dict(os.environ)
    if home:
        e["LING_HOME"] = home.replace("\\", "/")
    e["PYTHONUTF8"] = "1"
    e.pop("PYTHONHOME", None)
    e.pop("PYTHONPATH", None)
    return e


def die(msg):
    sys.stderr.write("ling: %s\n" % msg)
    return 1


def cmd_targets(lingc):
    subprocess.run([lingc, "--targets"], env=env_for_child(find_home()))
    return 0


def cmd_version(lingc):
    subprocess.run([lingc, "--version"], env=env_for_child(find_home()))
    return 0


def cmd_enc(lingc):
    subprocess.run([lingc, "--dump-enc"], env=env_for_child(find_home()))
    return 0


def cmd_build(lingc, src, extra):
    r = subprocess.run([lingc] + extra + [src], env=env_for_child(find_home()))
    return r.returncode


def default_target():
    """解释执行支持哪些目标的系统调用，就用哪个当默认。

    linux 是解释器支持得最全的一档（read/write/openat/close/exit/getpid/clock/nanosleep）；
    想要别的平台就显式 -t。
    """
    return "linux"


def compile_to(lingc, src, out, target, home):
    r = subprocess.run([lingc, "-t", target, "-o", out, src],
                       capture_output=True, env=env_for_child(home))
    return r.returncode, (r.stdout + r.stderr).decode("utf-8", "replace")


def run_product(path, args, stdin_bytes=b""):
    import a64run
    try:
        code, cpu = a64run.run_elf(path, list(args), stdin=stdin_bytes)
    except RuntimeError as e:
        sys.stderr.write("ling: 执行失败：%s\n" % e)
        return 125
    sys.stdout.buffer.write(cpu.stdout)
    sys.stdout.flush()
    return code


def cmd_run(lingc, src, extra):
    if not os.path.exists(src):
        return die("找不到文件 %s" % src)
    target = default_target()
    args = []
    i = 0
    while i < len(extra):
        a = extra[i]
        if a in ("-t", "--target") and i + 1 < len(extra):
            target = extra[i + 1]
            i += 2
            continue
        if a.startswith("-t=") or a.startswith("--target="):
            target = a.split("=", 1)[1]
            i += 1
            continue
        if a == "--":
            args += extra[i + 1:]
            break
        args.append(a)
        i += 1
    home = find_home()
    if not find_vm():
        return die("找不到执行引擎 tools/a64run.py（发行包里应在 lib/ 下）")
    tmp = tempfile.mkdtemp(prefix="ling-run-")
    out = os.path.join(tmp, "a.out")
    rc, msg = compile_to(lingc, src, out, target, home)
    if rc != 0:
        sys.stderr.write(msg)
        return rc
    code = run_product(out, args, sys.stdin.buffer)
    shutil.rmtree(tmp, ignore_errors=True)
    return code


def cmd_test(lingc):
    """跑一遍已知答案语料：能跑通 = 这台机器上的安装完好。"""
    if not find_vm():
        return die("找不到执行引擎 tools/a64run.py")
    root = find_root() or os.getcwd()
    tests = None
    for d in (os.path.join(root, "tests"), os.path.join(os.path.dirname(os.path.dirname(root)), "tests")):
        if os.path.isdir(d):
            tests = d
            break
    if not tests:
        return die("找不到 tests/ 目录（发行包里应带上）")
    ok = bad = skip = 0
    import a64run
    for fn in sorted(os.listdir(tests)):
        if not fn.endswith(".ling"):
            continue
        exp = os.path.join(tests, fn[:-5] + ".expect.txt")
        if not os.path.exists(exp):
            skip += 1
            continue
        tmp = tempfile.mkdtemp(prefix="ling-test-")
        out = os.path.join(tmp, "a.out")
        rc, msg = compile_to(lingc, os.path.join(tests, fn), out, "linux", find_home())
        if rc != 0:
            print("  FAIL %-20s 编译失败" % fn)
            bad += 1
            continue
        stdin_path = os.path.join(tests, fn[:-5] + ".stdin.txt")
        stdin = open(stdin_path, "rb").read() if os.path.exists(stdin_path) else b""
        try:
            code, cpu = a64run.run_elf(out, [], stdin=stdin)
        except RuntimeError as e:
            print("  FAIL %-20s 执行失败：%s" % (fn, e))
            bad += 1
            continue
        want = open(exp, "rb").read().replace(b"\r\n", b"\n").rstrip(b"\n")
        got = bytes(cpu.stdout).replace(b"\r\n", b"\n").rstrip(b"\n")
        if got == want:
            print("  OK   %-20s 输出逐字一致（退出码 %d）" % (fn, code))
            ok += 1
        else:
            print("  FAIL %-20s 输出不一致（got %d / want %d 字节）" % (fn, len(got), len(want)))
            bad += 1
        shutil.rmtree(tmp, ignore_errors=True)
    print("")
    print("SELFTEST: OK=%d FAIL=%d SKIP(无 expect)=%d" % (ok, bad, skip))
    return 1 if bad else 0


REPL_BANNER = """翎 (Ling) %s —— 交互式
  输入表达式直接看结果；语句（! $ @ ? ~ * 开头的行）按原样执行。
  以 : = > 开头会进入多行模式，空行结束。Ctrl-Z 或 .exit 退出。
"""


def repl(lingc):
    ver = "1.7.0"
    try:
        r = subprocess.run([lingc, "--version"], capture_output=True,
                           env=env_for_child(find_home()))
        ver = (r.stdout or b"").decode("utf-8", "replace").strip().split()[-1] or ver
    except Exception:
        pass
    sys.stdout.write(REPL_BANNER % ver)
    buf = []
    multiline = False
    while True:
        prompt = "... " if buf else ">>> "
        try:
            line = input(prompt)
        except EOFError:
            sys.stdout.write("\n")
            return 0
        except KeyboardInterrupt:
            sys.stdout.write("\n")
            buf = []
            continue
        if line.strip() in (".exit", ".quit", "exit()"):
            return 0
        if not line.strip():
            if not buf:
                continue
            src = "\n".join(buf) + "\n"
            buf = []
            multiline = False
        else:
            mark = line.lstrip()[:1]
            if not buf and mark in (":", "=", ">"):
                multiline = True
            buf.append(line)
            if multiline:
                continue
            src = "\n".join(buf) + "\n"
            buf = []
        code = _repl_run(lingc, src)
        if code not in (0, None):
            sys.stderr.write("（退出码 %d）\n" % code)


REPL_PRELUDE = "> io\n> str\n> mem\n> list\n> math\n> fs\n> args\n> time\n> rand\n> json\n> sort\n> map\n> utf8\n> path\n> bytes\n> test\n"
REPL_STMT_MARKS = ("!", "$", "@", "?", "\\", "~", "*", "^")


def _repl_run(lingc, src):
    """把一段输入包成一个完整程序再编+跑。"""
    lines = [l for l in src.splitlines() if l.strip()]
    if not lines:
        return None
    is_program = any(l.lstrip().startswith(m) for m in (":", "=", ">"))
    if is_program:
        prog = src if "> io" in src else REPL_PRELUDE + "\n" + src
    else:
        body = []
        for l in lines:
            if l.lstrip().startswith(REPL_STMT_MARKS):
                body.append("  " + l.strip())
            else:
                body.append("  ! io.println(%s)" % l.strip().rstrip(";"))
        prog = REPL_PRELUDE + "\n= main() int\n" + "\n".join(body) + "\n  ^ 0\n"
    tmp = tempfile.mkdtemp(prefix="ling-repl-")
    srcf = os.path.join(tmp, "repl.ling")
    out = os.path.join(tmp, "a.out")
    with open(srcf, "w", encoding="utf-8", newline="\n") as f:
        f.write(prog)
    rc, msg = compile_to(lingc, srcf, out, default_target(), find_home())
    if rc != 0:
        sys.stderr.write(msg)
        shutil.rmtree(tmp, ignore_errors=True)
        return rc
    code = run_product(out, [], sys.stdin.buffer)
    shutil.rmtree(tmp, ignore_errors=True)
    return code


USAGE = """用法: ling [选项] [文件.ling] [参数...]

  ling                   交互式（REPL）
  ling 文件.ling          编译并运行（等同 ling run）
  ling run 文件.ling [-t 目标] [-- 程序参数...]
  ling build 文件.ling [-t 目标] [-o 产物]
  ling targets           列出可编目标
  ling test              自检（跑已知答案语料）
  ling enc               打印机器码编码表
  ling version           版本
"""


def main(argv):
    if not argv:
        lingc = find_lingc()
        if not lingc:
            return die("找不到 lingc（编译器）。发行包里应在 bin/ 下，开发态在 build/ 下")
        return repl(lingc)
    cmd = argv[0]
    if cmd in ("-h", "--help", "help"):
        sys.stdout.write(USAGE)
        return 0
    if cmd in ("-V", "--version", "version"):
        lingc = find_lingc()
        return cmd_version(lingc) if lingc else die("找不到 lingc")
    if cmd == "targets":
        lingc = find_lingc()
        return cmd_targets(lingc) if lingc else die("找不到 lingc")
    if cmd == "enc":
        lingc = find_lingc()
        return cmd_enc(lingc) if lingc else die("找不到 lingc")
    if cmd == "test":
        lingc = find_lingc()
        return cmd_test(lingc) if lingc else die("找不到 lingc")
    if cmd == "build":
        lingc = find_lingc()
        return cmd_build(lingc, argv[-1], argv[1:-1]) if lingc else die("找不到 lingc")
    if cmd == "run":
        lingc = find_lingc()
        if not lingc:
            return die("找不到 lingc")
        if len(argv) < 2:
            return die("ling run 后面要给文件名")
        return cmd_run(lingc, argv[1], argv[2:])
    # 直接 `ling 文件.ling`
    if cmd.endswith(".ling") or os.path.exists(cmd):
        lingc = find_lingc()
        if not lingc:
            return die("找不到 lingc")
        return cmd_run(lingc, cmd, argv[1:])
    sys.stderr.write(USAGE)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
