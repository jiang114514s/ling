#!/usr/bin/env python3
"""link_smoke.py — 自举编译器的「模块链接」冒烟测试。

背景：`import "x"` 现在会真链接（模块体也编进产物，名字修饰成 `模块.函数`）。
这个脚本用**自带的最小模块**（不依赖 rt 的复杂度）验证这条链路：

  fixture 模块 `mm.ling`：结构体 + 模块全局 + cast + 字段读
  主程序：`import "mm"`，调 `mm.probe()` 与 `mm.f(null)`

判据：宿主编的产物与自举链编的产物，**退出码必须一致**。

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
HEAP = "4194304"

MODULE = """type MBlk = struct { next: *MBlk, size: int }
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
"""

MAIN = """import "mm"

fn main() -> int {
    return mm.probe() + mm.f(null)
}
"""


def run(cmd):
    return subprocess.run(cmd, capture_output=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()

    work = tempfile.mkdtemp(prefix="link_smoke_")
    try:
        rt = os.path.join(work, "rt")
        os.makedirs(rt)
        with open(os.path.join(rt, "mm.ling"), "w", encoding="utf-8") as f:
            f.write(MODULE)
        src = os.path.join(work, "m.ling")
        with open(src, "w", encoding="utf-8") as f:
            f.write(MAIN)

        boot3 = os.path.join(work, "boot3.elf")
        r = run([LINGC, "--heap", HEAP, "-t", "linux", "-o", boot3, BOOT_SRC])
        if r.returncode != 0 or not os.path.exists(boot3):
            print("FAIL 宿主编不出自举编译器")
            sys.stderr.write(r.stderr.decode("utf-8", "replace"))
            return 2

        # 宿主链
        host = os.path.join(work, "host.elf")
        r = run([LINGC, "-I", rt, "-t", "linux", "-o", host, src])
        if r.returncode != 0:
            print("FAIL 宿主编不过这个用例")
            sys.stderr.write(r.stderr.decode("utf-8", "replace"))
            return 2
        rh = run([LING, "x", host])
        host_code = rh.returncode

        # 自举链（真链接）
        boot = os.path.join(work, "boot.elf")
        r = run([LING, "x", boot3, "--rt", rt, src, boot])
        if not os.path.exists(boot):
            print("FAIL 自举链编不出这个用例")
            sys.stderr.write((r.stderr + r.stdout).decode("utf-8", "replace"))
            return 1
        rb = run([LING, "x", boot])
        boot_code = rb.returncode

        ok = host_code == boot_code
        print("LINK-SMOKE=%s  宿主=%d 自举=%d" % ("PASS" if ok else "FAIL", host_code, boot_code))
        return 0 if ok else 1
    finally:
        if a.keep:
            print("临时目录：%s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
