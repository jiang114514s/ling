#!/usr/bin/env python3
"""extract_cases.py — 把 bootstrap/run.sh 里内联的 `c 名字 '源码'` 用例抽成文件。

为什么要抽：run.sh 的 27 条用例是以 shell 单引号字符串内联的，只能在 POSIX shell
里跑。抽成 .ling 文件之后，同一批用例就能被别的裁判复用（比如 tools/a64check.py
的差分模式，在没有 ARM 机器的本机上跑）。

用法：python3 tools/extract_cases.py [输出目录]（默认 build/cases_run）
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN_SH = os.path.join(ROOT, "bootstrap", "run.sh")

CASE_HEAD = re.compile(r"(?m)^c ([A-Za-z_][A-Za-z0-9_]*) ")


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "cases_run")
    os.makedirs(out_dir, exist_ok=True)
    text = open(RUN_SH, encoding="utf-8").read()
    heads = list(CASE_HEAD.finditer(text))
    n = 0
    for i, m in enumerate(heads):
        start = m.end()
        end = heads[i + 1].start() if i + 1 < len(heads) else len(text)
        chunk = text[start:end]
        # 用例体就是紧随其后的单引号字符串：从第一个 ' 到这一块里最后一个 '
        a = chunk.find("'")
        b = chunk.find("'", a + 1)
        if a < 0 or b <= a:
            print("  跳过 %s（没认出引号）" % m.group(1))
            continue
        body = chunk[a + 1:b]
        with open(os.path.join(out_dir, m.group(1) + ".ling"), "w",
                  encoding="utf-8", newline="\n") as f:
            f.write(body if body.endswith("\n") else body + "\n")
        n += 1
    print("抽出 %d 条用例 → %s" % (n, out_dir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
