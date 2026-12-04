#!/usr/bin/env python3
"""enc_local.py — 用宿主 gcc（本身就是 aarch64）当裁判核对编码。
每条期望值都是从 objdump 实测反推的，不靠手算。"""
import subprocess, sys

CASES = [
    ("str  x0, [sp, #0]",    0xF90003E0),
    ("str  x0, [x29, #0]",   0xF90003A0),
    ("str  x0, [x29, #16]",  0xF9000BA0),
    ("str  x0, [x29, #32]",  0xF90013A0),
    ("ldr  x0, [x29, #0]",   0xF94003A0),
    ("ldr  x0, [x29, #16]",  0xF9400BA0),
    ("ldr  x0, [x29, #32]",  0xF94013A0),
    ("ldr  x1, [x29, #32]",  0xF94013A1),
    ("sub  x0, x1, x0",      0xCB000020),
    ("sub  x0, x0, x1",      0xCB010000),
    ("sdiv x0, x1, x0",      0x9AC00C20),
    ("sdiv x0, x0, x1",      0x9AC10C00),
    ("sdiv x2, x0, x1",      0x9AC10C02),
    ("sdiv x2, x1, x0",      0x9AC00C22),
    ("msub x0, x2, x1, x0",  0x9B018040),
    ("msub x0, x2, x0, x1",  0x9B008440),
    ("cmp  x1, x0",          0xEB00003F),
    ("cmp  x0, x1",          0xEB01001F),
    ("mov  x0, x1",          0xAA0103E0),
    ("str  x0, [sp, #8]",    0xF90007E0),
    ("str  x0, [sp, #16]",   0xF9000BE0),
    ("str  x0, [sp, #32]",   0xF90013E0),
    ("str  x0, [sp, #64]",   0xF90023E0),
    ("str  x1, [sp, #16]",   0xF9000BE1),
    ("str  x30, [sp, #16]",  0xF9000BFE),
    ("ldr  x0, [sp, #0]",    0xF94003E0),
    ("ldr  x0, [sp, #8]",    0xF94007E0),
    ("ldr  x0, [sp, #16]",   0xF9400BE0),
    ("ldr  x0, [sp, #32]",   0xF94013E0),
    ("ldr  x1, [sp, #16]",   0xF9400BE1),
    ("ldr  x2, [sp, #16]",   0xF9400BE2),
    ("sub  sp, sp, #0",      0xD10003FF),
    ("sub  sp, sp, #32",     0xD10083FF),
    ("sub  sp, sp, #272",    0xD10443FF),
    ("add  sp, sp, #0",      0x910003FF),
    ("add  sp, sp, #16",     0x910043FF),
    ("add  sp, sp, #32",     0x910083FF),
    ("add  sp, sp, #272",    0x910443FF),
    ("mov  x29, sp",         0x910003FD),
    ("ret",                  0xD65F03C0),
    ("cset x0, eq",          0x9A9F17E0),
    ("cset x0, ne",          0x9A9F07E0),
    ("cset x0, ge",          0x9A9FB7E0),
    ("cset x0, lt",          0x9A9FA7E0),
    ("cset x0, gt",          0x9A9FD7E0),
    ("cset x0, le",          0x9A9FC7E0),
    ("ldr x0, [x1, #0]",     0xF9400020),
    ("ldr x0, [x1, #8]",     0xF9400420),
    ("ldr x0, [x1, #16]",    0xF9400820),
    ("str x0, [x1, #0]",     0xF9000020),
    ("str x0, [x1, #16]",    0xF9000820),
    ("add x0, x1, #8",       0x91002020),
    ("stp  x29, x30, [sp, #0]",   0xA9007BFD),
    ("stp  x29, x30, [sp, #16]",  0xA9017BFD),
    ("stp  x29, x30, [sp, #32]",  0xA9027BFD),
    ("ldp  x29, x30, [x29, #0]",  0xA9407BBD),
    ("ldp  x29, x30, [x29, #16]", 0xA9417BBD),
    ("ldp  x29, x30, [x29, #32]", 0xA9427BBD),
    ("str  x0, [sp, #-16]!", 0xF81F0FE0),
    ("ldr  x0, [sp], #16",   0xF84107E0),
    ("mov  x0, x1",          0xAA0103E0),
    ("add  x0, x1, x0",      0x8B000020),
    ("sub  x0, x1, x0",      0xCB000020),
    ("mul  x0, x1, x0",      0x9B007C20),
    ("sdiv x0, x1, x0",      0x9AC00C20),
    ("sdiv x2, x1, x0",      0x9AC00C22),
    ("msub x0, x2, x0, x1",  0x9B008440),
    ("cmp  x1, x0",          0xEB00003F),
    ("cmp  x0, #0",          0xF100001F),
    ("neg  x0, x0",          0xCB0003E0),
    ("movz x0, #0",          0xD2800000),
    ("movz x8, #93",         0xD2800BA8),
    ("movk x0, #1, lsl #16", 0xF2A00020),
    ("movk x0, #1, lsl #32", 0xF2C00020),
    ("movk x0, #1, lsl #48", 0xF2E00020),
    ("svc  #0",              0xD4000001),
    ("b    .",               0x14000000),
    ("bl   .",               0x94000000),
]

bad = 0
for text, mine in CASES:
    with open("/tmp/enc_local.s", "w") as f:
        f.write(".text\n" + text + "\n")
    r = subprocess.run(["gcc", "-c", "-o", "/tmp/enc_local.o", "/tmp/enc_local.s"],
                       capture_output=True, text=True)
    if r.returncode:
        print(f"SKIP  {text:34s} {r.stderr.strip().splitlines()[0] if r.stderr else ''}")
        continue
    d = subprocess.run(["objdump", "-d", "/tmp/enc_local.o"],
                       capture_output=True, text=True).stdout
    truth = None
    for line in d.splitlines():
        p = line.split("\t")
        if len(p) >= 2:
            w = p[1].strip()
            if len(w) == 8 and all(c in "0123456789abcdef" for c in w):
                truth = int(w, 16)
    if truth is None:
        print(f"SKIP  {text}")
        continue
    if truth != mine:
        bad += 1
        print(f"FAIL  {text:34s} mine=0x{mine:08x}  gcc-as=0x{truth:08x}")

print(f"共 {len(CASES)} 条，不一致 {bad} 条")
sys.exit(1 if bad else 0)
