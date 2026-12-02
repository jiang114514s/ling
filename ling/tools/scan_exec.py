#!/usr/bin/env python3
"""scan_exec.py — 扫编译器源码，确认编译路径上没有调用外部程序。

为什么不能直接 grep：lingc.c 的注释里会写「execve 直接 EACCES」「不借 readelf」
这类散文说明，直接匹配会把说明当成代码，假警报。这里先把注释与字符串字面量
剥掉，再找真正的调用点。

唯一的例外是 --run 那条便利路径：fork 之后 exec 的是刚编出来的程序自己
（`execl(out`），不是任何编译器 / 汇编器 / 链接器。

用法：scan_exec.py <源码文件> [报告文件]
退出码 0 = 干净；1 = 发现了可疑调用（报告已写出）。
"""
import re
import sys


def strip(src: str) -> str:
    """剥掉注释与字符串/字符字面量，但保留行结构（换行不动），
    这样报出来的行号还是原始的。"""
    src = re.sub(r'/\*.*?\*/', lambda m: '\n' * m.group(0).count('\n'), src, flags=re.S)
    src = re.sub(r'//[^\n]*', '', src)
    src = re.sub(r'"(\\.|[^"\\\n])*"', '""', src)
    src = re.sub(r"'(\\.|[^'\\\n])*'", "''", src)
    return src


def main() -> int:
    if len(sys.argv) < 2:
        print("用法：scan_exec.py <源码文件> [报告文件]")
        return 2
    path = sys.argv[1]
    report = sys.argv[2] if len(sys.argv) > 2 else None

    code = strip(open(path, encoding='utf-8', errors='replace').read())
    pat = re.compile(r"[^_a-zA-Z0-9]"
                     r"(system|popen|execl|execle|execlp|execv|execvp|execve|posix_spawn)")

    hits = []
    for i, line in enumerate(code.split('\n'), 1):
        if not pat.search(line):
            continue
        # --run 便利路径：exec 的是刚编出来的产物自己
        if 'execl(out' in line:
            continue
        hits.append("%d: %s" % (i, line.strip()))

    if report:
        with open(report, 'w', encoding='utf-8') as f:
            f.write('\n'.join(hits) + ('\n' if hits else ''))

    if hits:
        print("FAIL 编译器里出现了调用外部程序的代码：")
        for h in hits:
            print(h)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
