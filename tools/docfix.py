#!/usr/bin/env python3
"""docfix.py — 按「文档审计」的清单做批量文本订正，每处都要求命中，否则报错退出。

为什么要有这个脚本而不是手改：这批订正都是「一句话里的一个数/一个断言」，
散在 8 个文件里，手改容易改一半、也说不清改了哪几处。脚本里每条都是
(old, new) 精确字符串，命中就换、不命中就当失败 —— 文档以后再漂，这里会立刻红。

用法：python3 tools/docfix.py [--dry]
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTER = os.path.dirname(ROOT)      # 外层目录（README.txt、库API手册、上手 都在这层）

FIXES = [
    # ── SPEC：版本号、关键字表、查找顺序（两处说三种，统一到与源码一致的那份）──
    (os.path.join(ROOT, "docs", "SPEC.md"),
     "# 翎 (Ling) 语言规范 v1.2",
     "# 翎 (Ling) 语言规范 v1.7"),
    (os.path.join(ROOT, "docs", "SPEC.md"),
     "8. 模块：`import \"io\"`。查找顺序 `-I` → `rt/<系统>/` → `rt/common/` → 源文件同目录。",
     "8. 模块：`import \"io\"`。查找顺序见 §8 的完整八段（`-I` → `LINGPATH` → `./libs` →\n"
     "   `./pkgs` → `~/.ling/lib` → `rt/<目标>/` → `rt/common/` → 源文件同目录）——\n"
     "   以 `src/lingc.c` 的 `search_dirs()` 为唯一真源。"),
    # ── ABI：补 sleep_ms 用的系统调用号 ──
    (os.path.join(ROOT, "docs", "ABI.md"),
     "  clock_gettime=113 uname=160`，`AT_FDCWD=-100`。",
     "  clock_gettime=113 uname=160 nanosleep=35`，`AT_FDCWD=-100`。"),
    # ── bootstrap/README：用例数与编码对照条数（16/66 是旧数字）──
    (os.path.join(ROOT, "bootstrap", "README.md"),
     "sh bootstrap/run.sh                          # 自举回归（16 条 · 与宿主编译器对比）",
     "sh bootstrap/run.sh                          # 自举回归（26 条 · 与宿主编译器对比）"),
    (os.path.join(ROOT, "bootstrap", "README.md"),
     "python3 tools/enc_check_host.py              # 66 条指令编码逐位对照 gcc",
     "python3 tools/enc_check_host.py              # 78 条指令编码逐位对照 gcc"),
    (os.path.join(ROOT, "bootstrap", "README.md"),
     "16 条用例里原先没有一条带 `> 行`；",
     "当时那 16 条用例里没有一条带 `> 行`；"),
    # ── 上手/README：产物名、引线判定、mem 函数数 ──
    (os.path.join(OUTER, "上手", "README.md"),
     "ling build 我的.ling                    # 产物是 我的.linux.o（已经是可执行文件）",
     "ling build 我的.ling                    # 产物是 我的.wrenos.o（默认目标是 wrenos；\n"
     "                                       # 要 linux 就加 -t linux → 我的.linux.o）"),
    (os.path.join(OUTER, "上手", "README.md"),
     "> 顺带：文件里只要有一行是引线标记（`> @ $ ! ? ^ ~ * \\`）开头，",
     "> 顺带：文件里只要有一个**逻辑行首**是 `^` `$` `\\` `@` 四个标记之一（实现就认这四个，\n"
     "> 不是全部十二个），"),
    # ── README：示例数、运行时模块清单（漏了 os/errno/glob/tty）──
    (os.path.join(ROOT, "README.md"),
     "外部文件夹里有一份「上手」目录，七个示例按顺序看就行：",
     "外部文件夹里有一份「上手」目录，17 个示例按顺序看就行："),
    (os.path.join(ROOT, "README.md"),
     "rt/common/*.ling   跨系统运行时：mem str utf8 io bytes path list map sort rand json time args env fs fmt test dyn event gui ui input_event 手机",
     "rt/common/*.ling   跨系统运行时（28 个模块）：mem str utf8 io bytes path list map sort rand\n"
     "                   json time args env fs fmt test dyn event gui ui input_event\n"
     "                   glob errno tty os math 手机"),
]


def main():
    dry = "--dry" in sys.argv
    bad = 0
    for path, old, new in FIXES:
        if not os.path.exists(path):
            print("FAIL 文件不存在：%s" % path)
            bad += 1
            continue
        text = open(path, encoding="utf-8").read()
        if old not in text:
            print("FAIL 没命中（%s）：%r" % (os.path.relpath(path, OUTER), old[:48]))
            bad += 1
            continue
        if dry:
            print("WOULD %s ← %r" % (os.path.relpath(path, OUTER), new[:48]))
            continue
        open(path, "w", encoding="utf-8", newline="\n").write(text.replace(old, new, 1))
        print("OK   %s" % os.path.relpath(path, OUTER))
    print("")
    if bad:
        print("DOCFIX=FAIL  %d 处没命中（文档可能又变了，改脚本或改文档）" % bad)
        return 1
    print("DOCFIX=PASS  %d 处订正全部命中" % len(FIXES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
