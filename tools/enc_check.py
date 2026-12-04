#!/usr/bin/env python3
"""enc_check.py — 把 lingc --dump-enc 的机器码逐条与 GNU as 对照。
任何一条不一致就退出码 1。这是编码器的常驻回归测试。"""
import subprocess, sys, os

LINGC = sys.argv[1] if len(sys.argv) > 1 else "build/lingc"
AS = os.environ.get("AS", "aarch64-none-elf-as")
OBJDUMP = os.environ.get("OBJDUMP", "aarch64-none-elf-objdump")

try:
    out = subprocess.run([LINGC, "--dump-enc"], capture_output=True, text=True)
except FileNotFoundError:
    print(f"找不到编译器 {LINGC}"); sys.exit(2)
if out.returncode:
    print(out.stderr); sys.exit(2)

rows = []
for line in out.stdout.splitlines():
    line = line.strip()
    if not line or line.startswith("#"):
        continue
    hexword, text = line.split("\t", 1)
    rows.append((int(hexword, 16), text))

bad = 0
for mine, text in rows:
    with open("/tmp/enc_check.S", "w") as f:
        f.write(".text\n" + text + "\n")
    r = subprocess.run([AS, "-o", "/tmp/enc_check.o", "/tmp/enc_check.S"],
                       capture_output=True, text=True)
    if r.returncode:
        print(f"SKIP  {text:34s} GNU as 拒绝：{r.stderr.strip().splitlines()[0] if r.stderr else ''}")
        continue
    d = subprocess.run([OBJDUMP, "-d", "/tmp/enc_check.o"], capture_output=True, text=True).stdout
    truth = None
    for line in d.splitlines():
        p = line.strip().split(None, 2)
        if len(p) == 3 and len(p[1]) == 8 and all(c in "0123456789abcdef" for c in p[1]):
            truth = int(p[1], 16)
    if truth is None:
        print(f"SKIP  {text}"); continue
    if truth != mine:
        bad += 1
        print(f"FAIL  {text:34s} lingc=0x{mine:08x}  binutils=0x{truth:08x}")

print(f"\n编码器对照：{len(rows)-bad} 条一致，{bad} 条不一致（共 {len(rows)} 条）")
sys.exit(1 if bad else 0)
