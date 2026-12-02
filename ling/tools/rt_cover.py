#!/usr/bin/env python3
"""rt_cover.py — 自举编译器能编多少 rt 模块？（经典形式前端的进度尺）

背景：`rt/common/*.ling` 全是**经典形式**（`import "x"` + 花括号），
而自举编译器 `bootstrap/lingc.ling` 原本只有引线形式前端 —— 这是自举路上最大的一道墙。
这个脚本量的就是这道墙还差多少：

  1. 宿主 `lingc` 把 `bootstrap/lingc.ling` 编成 boot3（带 4 MiB 语言堆）；
  2. 对 `rt/common/*.ling` 逐个跑 `boot3 --mod 模块.ling 产物`；
  3. 编出来就算过，报错就打印首行原因。

`--mod` 是「只验模块能不能编出来」的模式：没有 main 就补一个空壳，
还没链接的库函数留成 nop 并计数（不追求产物可运行）。

用法：
    python tools/rt_cover.py                 # 全量
    python tools/rt_cover.py --only bytes mem str
    python tools/rt_cover.py --keep          # 保留产物与日志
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
RT = os.path.join(ROOT, "rt", "common")
HEAP = "4194304"          # boot3 的语言堆：够编 2200 行源码，又不会把解释器页表撑爆


def build_boot3(work):
    out = os.path.join(work, "boot3.elf")
    r = subprocess.run([LINGC, "--heap", HEAP, "-t", "linux", "-o", out, BOOT_SRC],
                       capture_output=True)
    if r.returncode != 0 or not os.path.exists(out):
        sys.stderr.write("宿主编不过自举编译器：\n" + r.stderr.decode("utf-8", "replace"))
        return None
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*", default=None)
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()

    mods = sorted(m[:-5] for m in os.listdir(RT) if m.endswith(".ling"))
    if a.only:
        mods = [m for m in mods if m in a.only]

    work = tempfile.mkdtemp(prefix="rt_cover_")
    try:
        boot3 = build_boot3(work)
        if not boot3:
            return 2
        ok, fail = [], []
        for m in mods:
            src = os.path.join(RT, m + ".ling")
            prod = os.path.join(work, m + ".elf")
            r = subprocess.run([LING, "x", boot3, "--mod", "--rt", RT, src, prod], capture_output=True)
            if os.path.exists(prod):
                ok.append(m)
                os.remove(prod)
            else:
                both = (r.stderr + r.stdout).decode("utf-8", "replace").strip()
                msg = (both.splitlines() or [""])[-1]
                fail.append((m, msg))
        print("RT-COVER: 通过 %d / %d" % (len(ok), len(mods)))
        for m in ok:
            print("  OK   %s" % m)
        for m, msg in fail:
            print("  FAIL %-10s %s" % (m, msg))
        return 0 if not fail else 1
    finally:
        if a.keep:
            print("临时目录：%s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
