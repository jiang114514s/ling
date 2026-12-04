#!/usr/bin/env python3
"""link_smoke.py — 自举编译器的「模块链接」冒烟测试。

三组用例，覆盖链接的不同深度：

  1. 自带最小模块（结构体、模块全局、cast、字段读/写）
  2. 真 rt：`import "mem"` + `mem.alloc` + 字节读写 → 退出码 42
  3. 真 rt：`import "io"` + `io.println("...")` → 标准输出逐字比对

判据：自举链编出来的产物必须真的跑出期望结果（退出码 / 输出）。

用法：
    python tools/link_smoke.py [--keep]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINGC = os.path.join(ROOT, "build", "lingc.exe")
if not os.path.exists(LINGC):
    LINGC = os.path.join(ROOT, "build", "lingc")
LING = os.path.join(ROOT, "build", "ling.exe")
BOOT_SRC = os.path.join(ROOT, "bootstrap", "lingc.ling")
RT_COMMON = os.path.join(ROOT, "rt", "common")
RT_SYS = os.path.join(ROOT, "rt", "linux")
HEAP = "4194304"

FIXTURE_MOD = """type MBlk = struct { next: *MBlk, size: int }
var flist: *MBlk = null

fn f(p: *void) -> int {
    var b: *MBlk = cast(*MBlk, p)
    if b == null { return 7 }
    return b.size
}

fn probe() -> int {
    var cur = flist
    if cur == null { return 3 }
    return cur.size
}

fn store(n: int) -> int {
    var q: *MBlk = cast(*MBlk, null)
    if q == null { return n }
    q.size = n
    return q.size
}
"""

FIXTURE_MAIN = """import "mm"

fn main() -> int {
    return mm.probe() + mm.f(null) + mm.store(0)
}
"""

RT_MEM = """import "mem"

fn main() -> int {
    var p: *byte = mem.alloc(8)
    if p == null { return 1 }
    p[0] = 42
    return cast(int, p[0])
}
"""

LOCAL_ARR = """fn main() -> int {
    var buf: [8]byte
    var i = 0
    while i < 8 { buf[i] = 48 + i; i += 1 }
    return cast(int, buf[7]) - 48
}
"""

RT_NUM = """import "str"

fn main() -> int {
    var s = str.num(7)
    return s.len
}
"""

RT_IO_NUM = """import "io"

fn main() -> int {
    ! io.println(7)
    ! io.println(1234)
    ^ 0
}
"""

RT_IO = """import "io"

fn main() -> int {
    ! io.println("hello ling")
    ^ 0
}
"""


def run(cmd):
    return subprocess.run(cmd, capture_output=True)


def build_boot3(work):
    out = os.path.join(work, "boot3.elf")
    r = run([LINGC, "--heap", HEAP, "-t", "linux", "-o", out, BOOT_SRC])
    if r.returncode != 0 or not os.path.exists(out):
        sys.stderr.write("宿主编不过自举编译器\n" + (r.stderr + r.stdout).decode("utf-8", "replace"))
        return None
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()

    work = tempfile.mkdtemp(prefix="link_smoke_")
    try:
        boot3 = build_boot3(work)
        if not boot3:
            return 2
        rt = os.path.join(work, "rt")
        os.makedirs(rt)
        with open(os.path.join(rt, "mm.ling"), "w", encoding="utf-8") as f:
            f.write(FIXTURE_MOD)

        fails = 0

        # 1) 自带最小模块
        src = os.path.join(work, "m1.ling")
        open(src, "w", encoding="utf-8").write(FIXTURE_MAIN)
        boot = os.path.join(work, "m1.elf")
        r = run([LING, "x", boot3, "--rt", rt, src, boot])
        if not os.path.exists(boot):
            print("FAIL fixture: 编不出")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            fails += 1
        else:
            code = run([LING, "x", boot]).returncode
            ok = code == 10
            print("%s fixture     期望=10 得到=%d" % ("PASS" if ok else "FAIL", code))
            fails += 0 if ok else 1

        # 2) 真 rt：mem
        src = os.path.join(work, "m2.ling")
        open(src, "w", encoding="utf-8").write(RT_MEM)
        boot = os.path.join(work, "m2.elf")
        r = run([LING, "x", boot3, "--rt", RT_COMMON, "--rtsys", RT_SYS, src, boot])
        if not os.path.exists(boot):
            print("FAIL rt-mem: 编不出")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            fails += 1
        else:
            code = run([LING, "x", boot]).returncode
            ok = code == 42
            print("%s rt-mem      期望=42 得到=%d" % ("PASS" if ok else "FAIL", code))
            fails += 0 if ok else 1

        # 3) 真 rt：io.println（输出还要对）
        src = os.path.join(work, "m3.ling")
        open(src, "w", encoding="utf-8").write(RT_IO)
        boot = os.path.join(work, "m3.elf")
        r = run([LING, "x", boot3, "--rt", RT_COMMON, "--rtsys", RT_SYS, src, boot])
        if not os.path.exists(boot):
            print("FAIL rt-io: 编不出")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            fails += 1
        else:
            rr = run([LING, "x", boot])
            out = rr.stdout.decode("utf-8", "replace")
            ok = out.strip() == "hello ling" and rr.returncode == 0
            print("%s rt-io       期望='hello ling' 得到=%r" % ("PASS" if ok else "FAIL", out))
            fails += 0 if ok else 1

        # 4) 本地数组（栈内）—— 已知未达标：数组落在 x29 之下会覆盖调用者帧，
        #    这一步只做「能编出来」的检查，数值判定留给修好之后（见 README）
        # (skip)
        src = os.path.join(work, "m4.ling")
        open(src, "w", encoding="utf-8").write(LOCAL_ARR)
        boot = os.path.join(work, "m4.elf")
        r = run([LING, "x", boot3, "--rt", RT_COMMON, "--rtsys", RT_SYS, src, boot])
        if not os.path.exists(boot):
            print("FAIL local-arr: 编不出")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            fails += 1
        else:
            code = run([LING, "x", boot]).returncode
            ok = code == 7
            print("%s local-arr   期望=7 得到=%d" % ("PASS" if ok else "FAIL", code))
            fails += 0 if ok else 1

        # 5) str.num（内部用本地数组 [24]byte）
        src = os.path.join(work, "m5.ling")
        open(src, "w", encoding="utf-8").write(RT_NUM)
        boot = os.path.join(work, "m5.elf")
        r = run([LING, "x", boot3, "--rt", RT_COMMON, "--rtsys", RT_SYS, src, boot])
        if not os.path.exists(boot):
            print("FAIL rt-num: 编不出")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            fails += 1
        else:
            code = run([LING, "x", boot]).returncode
            ok = code == 1
            print("%s rt-num      期望=1 得到=%d" % ("PASS" if ok else "FAIL", code))
            fails += 0 if ok else 1

        # 6) 整数重载：println(int) 要打印数字（走 str.num）
        src = os.path.join(work, "m6.ling")
        open(src, "w", encoding="utf-8").write(RT_IO_NUM)
        boot = os.path.join(work, "m6.elf")
        r = run([LING, "x", boot3, "--rt", RT_COMMON, "--rtsys", RT_SYS, src, boot])
        if not os.path.exists(boot):
            print("FAIL rt-io-num: 编不出")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            fails += 1
        else:
            rr = run([LING, "x", boot])
            out = rr.stdout.decode("utf-8", "replace").replace("\r", "").strip()
            ok = out == "7\n1234" and rr.returncode == 0
            print("%s rt-io-num    期望=7/1234 得到=%r" % ("PASS" if ok else "FAIL", out))
            fails += 0 if ok else 1

        print("LINK-SMOKE=%s" % ("PASS" if fails == 0 else "FAIL"))
        return 0 if fails == 0 else 1
    finally:
        if a.keep:
            print("临时目录：%s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
