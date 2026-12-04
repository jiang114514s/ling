#!/usr/bin/env python3
"""strlit_check.py — 字符串字面量到底有没有落进产物、地址对不对。

背景：自举编译器（bootstrap/lingc.ling）的字符串处理曾经有两个真 bug：
  1. 取内容时先调 lx_next，"abc" 被当成标识符吃掉 → 切片恒为空串，
     产物里一个字符串字节都没有（编译不报错，运行时读到空串）；
  2. 回填地址时多加了 TEXT_OFF → 地址整体偏 4 KiB，指到代码段尾的空白页。

这两个都不会让退出码变化（不读字符串的程序照样跑对），所以只靠"两版退出码相同"
永远发现不了 —— 必须直接看产物字节。这个脚本就是那个"直接看"：

  · 产物里必须能搜到字面量的字节；
  · 反过来，按 movz/movk 拼出来的立即数必须正好等于这些字节的装载地址
    （装载地址 = 段基址 + (文件偏移 − 段文件偏移)）。

用法：
    python3 tools/strlit_check.py 产物 [字面量...]     # 默认检查一个 "abc"
    python3 tools/strlit_check.py --boot 用例.ling      # 现编一遍再查
"""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINGC = os.environ.get("LINGC") or os.path.join(ROOT, "build", "lingc.exe")
if not os.path.exists(LINGC):
    LINGC = os.path.join(ROOT, "build", "lingc")
BOOT_SRC = os.path.join(ROOT, "bootstrap", "lingc.ling")


def load_elf(path):
    d = open(path, "rb").read()
    e_entry, e_phoff = struct.unpack_from("<QQ", d, 24)
    ehp, ephn = struct.unpack_from("<HH", d, 54)
    segs = []
    for i in range(ephn):
        o = e_phoff + i * ehp
        t, fl, off, va, _, fsz, msz, _ = struct.unpack_from("<IIQQQQQQ", d, o)
        if t == 1:
            segs.append({"off": off, "va": va, "fsz": fsz, "msz": msz, "flags": fl})
    return d, e_entry, segs


def movabs_immediates(code):
    """扫出所有 movz/movk 组合出来的立即数（只看 x0，够用）。"""
    out = []
    i = 0
    n = len(code)
    while i + 4 <= n:
        w = struct.unpack_from("<I", code, i)[0]
        if (w & 0x7F800000) == 0x52800000:          # movz x0, #imm, lsl #hw
            hw = (w >> 21) & 3
            val = ((w >> 5) & 0xFFFF) << (16 * hw)
            j = i + 4
            while j + 4 <= n:
                w2 = struct.unpack_from("<I", code, j)[0]
                if (w2 & 0x7F800000) != 0x72800000:
                    break
                hw2 = (w2 >> 21) & 3
                val = (val & ~(0xFFFF << (16 * hw2))) | (((w2 >> 5) & 0xFFFF) << (16 * hw2))
                j += 4
            out.append((i, val))
            i = j
        else:
            i += 4
    return out


def check(path, literals, verbose=True):
    d, entry, segs = load_elf(path)
    text = [s for s in segs if s["flags"] & 4]
    if not text:
        print("FAIL %s 没有可执行段" % path)
        return 1
    seg = text[0]
    code = d[seg["off"]:seg["off"] + seg["fsz"]]
    imms = movabs_immediates(code)
    bad = 0
    for lit in literals:
        raw = lit.encode("utf-8")
        pos = d.find(raw)
        if pos < 0:
            print("FAIL 产物里找不到字面量 %r（字符串根本没被写进文件）" % lit)
            bad += 1
            continue
        # 这个字节在哪个段里 → 算它装载后的地址
        seg_hit = None
        for s in segs:
            if s["off"] <= pos < s["off"] + max(s["fsz"], s["msz"]):
                seg_hit = s
                break
        if not seg_hit:
            print("FAIL 字面量 %r 落在任何段之外（file offset %d）" % (lit, pos))
            bad += 1
            continue
        want = seg_hit["va"] + (pos - seg_hit["off"])
        # 两种布局都要认：
        #   无头：str 值 = 正文地址          （自举编译器 2026-12 之前的样子）
        #   有头：str 值 = 正文地址 − 8      （宿主与本轮的布局：[0]=len(8B) 正文 NUL）
        # 判据不能只看地址：有头时要顺手核一下头里写的长度，否则「碰巧有个
        # movabs 指到正文前 8 字节」也会被当成通过。
        cands = [want]
        if pos >= 8:
            hdr = struct.unpack_from("<Q", d, pos - 8)[0]
            if hdr == len(raw):
                cands.append(want - 8)
        hit = [v for _, v in imms if v in cands]
        if hit:
            layout = "len 头 + 正文" if hit[0] != want else "无头"
            print("OK   字面量 %r 在文件 %d（VA 0x%x，%s），产物里有 movabs 指向它"
                  % (lit, pos, hit[0], layout))
        else:
            near = [v for _, v in imms if abs(v - want) < 0x10000]
            print("FAIL 字面量 %r 应在 VA 0x%x（或 len 头 %d），但 movabs 里没有这个值%s"
                  % (lit, want, want - 8,
                     ("（最近的：%s）" % ", ".join("0x%x" % v for v in near[:3])) if near else ""))
            bad += 1
    return 1 if bad else 0


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    if args[0] == "--boot":
        src = args[1]
        out = os.path.join(os.path.dirname(os.path.abspath(src)), "_strlit.boot")
        rc = subprocess.run([LINGC, "-t", "linux", "-o", out, BOOT_SRC],
                            capture_output=True).returncode
        if rc != 0:
            print("自举编译器编不过")
            return 2
        args = [out] + args[2:]
        # 用自举编译器编这个用例，产物才是被检查的对象
        prod = out + ".prod"
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "a64run.py"),
                        out, src, prod], capture_output=True)
        args[0] = prod
    path = args[0]
    literals = args[1:] or ["abc"]
    if not os.path.exists(path):
        print("找不到产物 %s" % path)
        return 2
    return check(path, literals)


if __name__ == "__main__":
    sys.exit(main())
