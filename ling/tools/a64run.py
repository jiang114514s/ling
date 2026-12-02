#!/usr/bin/env python3
"""a64run.py — 一个只认「翎生成的代码」的 AArch64 小解释器，用来在没有 ARM 机器的
机器上给自举当裁判。

为什么需要它：`bootstrap/run.sh` 的判定是「同一份源码让两个编译器各编一遍、各跑一次、
比退出码」，前提是能执行 AArch64 产物。开发机是 Android/aarch64 时这不是问题，
换到 x86-64 上整条验证链就断了。qemu 是标准解法，这里选另一条：**只解释 lingc 的
代码生成器会产出的那些指令形状**，遇到不认识的编码立刻停下并打印 pc/opcode。

它不是通用模拟器，也不打算是：
  · 指令覆盖是**显式**的：不认识的编码直接 `unsupported`，绝不猜；
  · 只实现 rt/<目标>/sys.ling 用到的系统调用（read/write/exit/getpid/clock/nanosleep）；
  · 内存是稀疏页表，不做 MMU 权限检查；没有信号、没有线程。

可信度靠「已知答案」建立：拿宿主编译器编出的 hello/fib/primes 等程序跑，
输出必须与真机上一致（这些程序在 Android/Linux 上跑过）。

用法：
    python3 tools/a64run.py 产物 [程序参数...]
    python3 tools/a64run.py --stats 产物         # 顺带打印指令统计与覆盖率
    python3 tools/a64run.py --max-insn N 产物

退出码 = 程序自己的退出码；解释器自身出错返回 200/201。
"""
import struct
import sys

PAGE = 4096
M64 = (1 << 64) - 1


def u(v):
    return v & M64


def s(v):
    v &= M64
    return v - (1 << 64) if v >> 63 else v


class Mem:
    """稀疏页表：只有被写过的页才分配（.bss 几十万字节也不会真占内存）。"""

    def __init__(self):
        self.pages = {}

    def read(self, addr, n):
        out = bytearray()
        addr = u(addr)
        while n > 0:
            off = addr % PAGE
            pg = self.pages.get(addr // PAGE)
            take = min(n, PAGE - off)
            out += bytes(take) if pg is None else pg[off:off + take]
            addr = u(addr + take)
            n -= take
        return bytes(out)

    def write(self, addr, data):
        addr = u(addr)
        i = 0
        while i < len(data):
            off = addr % PAGE
            take = min(len(data) - i, PAGE - off)
            pg = self.pages.get(addr // PAGE)
            if pg is None:
                pg = bytearray(PAGE)
                self.pages[addr // PAGE] = pg
            pg[off:off + take] = data[i:i + take]
            addr = u(addr + take)
            i += take

    def r64(self, a):
        return struct.unpack("<Q", self.read(a, 8))[0]

    def w64(self, a, v):
        self.write(a, struct.pack("<Q", u(v)))


class Halt(Exception):
    def __init__(self, code):
        self.code = code


class CPU:
    def __init__(self, mem, stdin=b"", verbose=False):
        self.m = mem
        self.x = [0] * 32
        self.sp = 0
        self.pc = 0
        self.flags = (0, 0, 0, 0)      # N Z C V
        self.n = 0
        self.stats = {}
        self.stdout = bytearray()
        self.stdin = stdin
        self.stdin_pos = 0
        self.verbose = verbose
        self.fake_ms = 1000            # 单调时钟：从 1000ms 起，sleep 会推进

    # ---------------- 寄存器存取 ----------------
    def rd(self, i):
        return (i >> 0) & 0x1F

    def rn(self, i):
        return (i >> 5) & 0x1F

    def rm(self, i):
        return (i >> 16) & 0x1F

    def get(self, r):
        return 0 if r == 31 else self.x[r]

    def get_sp(self, r):
        return self.sp if r == 31 else self.x[r]

    def set(self, r, v):
        if r != 31:
            self.x[r] = u(v)

    def set_sp(self, r, v):
        if r == 31:
            self.sp = u(v)
        else:
            self.x[r] = u(v)

    def bump(self, name):
        self.stats[name] = self.stats.get(name, 0) + 1

    # ---------------- 条件 ----------------
    def cond(self, c):
        N, Z, C, V = self.flags
        return [Z, not Z, C, not C, N, not N, V, not V,
                C and not Z, (not C) or Z, N == V, N != V,
                (not Z) and (N == V), Z or (N != V), True, True][c]

    def set_nz(self, res, sf):
        m = M64 if sf else 0xFFFFFFFF
        self.flags = (1 if (res & m) >> (63 if sf else 31) else 0,
                      1 if (res & m) == 0 else 0, self.flags[2], self.flags[3])

    def do_add(self, a, b, cin=0):
        return a + b + cin

    # ---------------- 主循环 ----------------
    def run(self, entry, max_insn=20_000_000):
        self.pc = entry
        try:
            while True:
                if self.n >= max_insn:
                    raise RuntimeError("指令数超过上限 %d（pc=0x%x）" % (max_insn, self.pc))
                self.step()
        except Halt as h:
            return h.code

    def step(self):
        pc = self.pc
        insn = struct.unpack("<I", self.m.read(pc, 4))[0]
        self.n += 1
        self.pc = u(pc + 4)

        # ---- 分支类 ----
        if (insn & 0xFC000000) == 0x14000000:                       # B
            self.pc = u(pc + (self._sext(insn & 0x3FFFFFF, 26) << 2))
            self.bump("b")
            return
        if (insn & 0xFC000000) == 0x94000000:                       # BL
            self.x[30] = u(pc + 4)
            self.pc = u(pc + (self._sext(insn & 0x3FFFFFF, 26) << 2))
            self.bump("bl")
            return
        if (insn & 0xFF000010) == 0x54000000:                       # B.cond
            if self.cond(insn & 0xF):
                self.pc = u(pc + (self._sext((insn >> 5) & 0x7FFFF, 19) << 2))
            self.bump("bcond")
            return
        if (insn & 0x7E000000) == 0x34000000:                       # CBZ/CBNZ
            sf = (insn >> 31) & 1
            notz = (insn >> 24) & 1
            v = self.get(self.rd(insn))
            hit = (v != 0) if notz else (v == 0)
            if not sf:
                v &= 0xFFFFFFFF
                hit = (v != 0) if notz else (v == 0)
            if hit:
                self.pc = u(pc + (self._sext((insn >> 5) & 0x7FFFF, 19) << 2))
            self.bump("cbz")
            return
        if (insn & 0xFFFFFC1F) == 0xD61F0000:                       # BR
            self.pc = u(self.get(self.rn(insn)))
            self.bump("br")
            return
        if (insn & 0xFFFFFC1F) == 0xD63F0000:                       # BLR
            self.x[30] = u(pc + 4)
            self.pc = u(self.get(self.rn(insn)))
            self.bump("blr")
            return
        if (insn & 0xFFFFFC1F) == 0xD65F0000:                       # RET
            r = self.rn(insn)
            self.pc = u(self.x[30] if r == 30 else self.get(r)) \
                if r != 30 else u(self.x[30])
            self.bump("ret")
            return
        if insn == 0xD4200000 or (insn & 0xFFE0001F) == 0xD4200000:  # BRK
            raise Halt(0x300 | ((insn >> 5) & 0xFFFF))
        if (insn & 0xFFE0001F) == 0xD4000001:                       # SVC #imm
            self._svc(insn >> 5 & 0xFFFF)
            return
        if insn == 0xD503201F:                                     # NOP
            return

        # ---- MOVZ / MOVN / MOVK ----
        if (insn & 0x7F800000) in (0x52800000, 0x12800000, 0x72800000):
            base = insn & 0x7F800000
            hw = (insn >> 21) & 3
            imm = (insn >> 5) & 0xFFFF
            rd = self.rd(insn)
            if base == 0x52800000:
                self.set(rd, imm << (16 * hw))
                self.bump("movz")
            elif base == 0x12800000:
                self.set(rd, u(~(imm << (16 * hw))))
                self.bump("movn")
            else:
                v = self.x[rd] if rd != 31 else 0
                v = (v & ~(0xFFFF << (16 * hw))) | (imm << (16 * hw))
                self.set(rd, v)
                self.bump("movk")
            return

        # ---- 位域 UBFM/SBFM（LSL/LSR/ASR 的立即数形式）----
        if (insn & 0x7F800000) in (0x53000000, 0x13000000):
            sf = (insn >> 31) & 1
            w = 64 if sf else 32
            mask = (1 << w) - 1
            immr = (insn >> 16) & 0x3F
            imms = (insn >> 10) & 0x3F
            src = (self.x[self.rn(insn)] if self.rn(insn) != 31 else 0) & mask
            # 位域移动的标准定义是「先右旋 immr，再取低 imms+1 位」：
            #   LSL #3 → immr=61, imms=60 → (src << 3) 且在 61 位处截断
            #   LSR #3 → immr=3,  imms=63 → src >> 3
            # 把它当成「非 imms==w-1 就是右移」是错的：那样 LSL 会被算成右移，
            # 数组/切片的「下标 × 元素大小」全部变成 0，于是所有写都落到 0 号元素
            # （症状：数组每个元素读出来都是最后写进去的那个值）。
            rot = src if immr == 0 else (((src >> immr) | (src << (w - immr))) & mask)
            val = rot & ((1 << (imms + 1)) - 1)
            if (insn & 0x7F800000) == 0x13000000 and ((val >> imms) & 1):
                val -= (1 << (imms + 1))          # SBFM：把第 imms 位当符号位扩展开
                val &= mask
            self.set(self.rd(insn), val)
            self.bump("bitfield")
            return

        # ---- 逻辑（寄存器，移位）----
        if (insn & 0x1F000000) == 0x0A000000 and ((insn >> 21) & 1) == 0:
            sf = (insn >> 31) & 1
            opc = (insn >> 29) & 3
            nbit = (insn >> 21) & 1
            a = self.get(self.rn(insn))
            b = self._shifted(self.get(self.rm(insn)), (insn >> 22) & 3, (insn >> 10) & 0x3F, sf)
            if nbit:
                b = u(~b)
            mask = M64 if sf else 0xFFFFFFFF
            if opc == 0:
                r = a & b; nm = "and"
            elif opc == 1:
                r = a | b; nm = "orr"
            elif opc == 2:
                r = a ^ b; nm = "eor"
            else:
                r = a & b; nm = "ands"
            self.set(self.rd(insn), r & mask)
            if opc == 3:
                self.set_nz(r & mask, sf)
            self.bump(nm)
            return

        # ---- 加/减（寄存器，移位）----
        if (insn & 0x1F200000) == 0x0B000000:
            sf = (insn >> 31) & 1
            sub = (insn >> 30) & 1
            sfl = (insn >> 29) & 1
            a = self.get(self.rn(insn))
            b = self._shifted(self.get(self.rm(insn)), (insn >> 22) & 3, (insn >> 10) & 0x3F, sf)
            mask = M64 if sf else 0xFFFFFFFF
            if not sf:
                a &= mask; b &= mask
            r = (a - b) if sub else (a + b)
            self.set(self.rd(insn), r & mask)
            if sfl:
                self._flags(a & mask, b & mask, r & mask, sub, sf)
            self.bump("sub" if sub else "add")
            return

        # ---- 加/减（立即数）----
        if (insn & 0x1F000000) in (0x11000000, 0x51000000):
            sf = (insn >> 31) & 1
            sub = (insn >> 30) & 1
            sfl = (insn >> 29) & 1
            imm = (insn >> 10) & 0xFFF
            sh = (insn >> 22) & 3
            if sh == 1:
                imm <<= 12
            a = self.get_sp(self.rn(insn))
            mask = M64 if sf else 0xFFFFFFFF
            a &= mask
            r = (a - imm) if sub else (a + imm)
            # 关键细节：ADD/SUB (immediate) 里 Rd=31 只在 S=0 时表示 SP；
            # S=1（cmp / subs）时 Rd=31 是 XZR，只留标志位。写错这里会静默把
            # 栈指针清成 0（`cmp x0,#0` 变成 `sp = x0 - 0`）。
            if sfl:
                self.set(self.rd(insn), r & mask)
            else:
                self.set_sp(self.rd(insn), r & mask)
            if sfl:
                self._flags(a, imm, r & mask, sub, sf)
            self.bump("sub_imm" if sub else "add_imm")
            return

        # ---- 乘加 / 乘减 ----
        if (insn & 0x1F000000) == 0x1B000000 and ((insn >> 15) & 1) == 0 and ((insn >> 21) & 1) == 0:
            sf = (insn >> 31) & 1
            mask = M64 if sf else 0xFFFFFFFF
            a = self.get(self.rn(insn)) & mask
            b = self.get(self.rm(insn)) & mask
            c = self.get((insn >> 10) & 0x1F) & mask
            sub = (insn >> 15) & 1
            self.set(self.rd(insn), (c - a * b) & mask if sub else (c + a * b) & mask)
            self.bump("mul")
            return
        if (insn & 0x1F000000) == 0x1B000000:                       # MADD/MSUB（bit15 判 sub）
            sf = (insn >> 31) & 1
            mask = M64 if sf else 0xFFFFFFFF
            a = self.get(self.rn(insn)) & mask
            b = self.get(self.rm(insn)) & mask
            c = self.get((insn >> 10) & 0x1F) & mask
            if (insn >> 15) & 1:
                self.set(self.rd(insn), (c - a * b) & mask)
                self.bump("msub")
            else:
                self.set(self.rd(insn), (c + a * b) & mask)
                self.bump("madd")
            return

        # ---- 除法 / 变量移位 ----
        if (insn & 0x1FE0FC00) in (0x1AC00C00, 0x1AC00800):
            sf = (insn >> 31) & 1
            mask = M64 if sf else 0xFFFFFFFF
            a = self.get(self.rn(insn)) & mask
            b = self.get(self.rm(insn)) & mask
            if (insn & 0x1FE0FC00) == 0x1AC00C00:                  # SDIV
                sa = a - (1 << (32 if not sf else 64)) if a >> (31 if not sf else 63) else a
                sb = b - (1 << (32 if not sf else 64)) if b >> (31 if not sf else 63) else b
                r = 0 if sb == 0 else int(abs(sa) // abs(sb)) * (1 if (sa < 0) == (sb < 0) else -1)
                self.bump("sdiv")
            else:                                                  # UDIV
                r = 0 if b == 0 else a // b
                self.bump("udiv")
            self.set(self.rd(insn), r & mask)
            return
        if (insn & 0x1FE0FC00) in (0x1AC02000, 0x1AC02400, 0x1AC02800):
            sf = (insn >> 31) & 1
            w = 64 if sf else 32
            mask = M64 if sf else 0xFFFFFFFF
            a = self.get(self.rn(insn)) & mask
            b = self.get(self.rm(insn)) & (w - 1)
            k = insn & 0x1FE0FC00
            if k == 0x1AC02000:
                r = (a << b) & mask; nm = "lslv"
            elif k == 0x1AC02400:
                r = a >> b; nm = "lsrv"
            else:
                v = a - (1 << w) if a >> (w - 1) else a
                r = (v >> b) & mask; nm = "asrv"
            self.set(self.rd(insn), r)
            self.bump(nm)
            return

        # ---- CSEL / CSINC（cset 就是 csinc rd, zr, zr, !cond）----
        if (insn & 0x1FE00C00) in (0x1A800000, 0x1A800400):
            sf = (insn >> 31) & 1
            mask = M64 if sf else 0xFFFFFFFF
            a = self.get(self.rn(insn)) & mask
            b = self.get(self.rm(insn)) & mask
            ok = self.cond((insn >> 12) & 0xF)
            if (insn & 0x1FE00C00) == 0x1A800000:
                r = a if ok else b
                nm = "csel"
            else:
                r = a if ok else (b + 1)
                nm = "csinc"
            self.set(self.rd(insn), r & mask)
            self.bump(nm)
            return

        # ---- 访存：无符号立即数 ----
        if (insn & 0x3B000000) == 0x39000000:
            size = (insn >> 30) & 3
            opc = (insn >> 22) & 3
            base = self.get_sp(self.rn(insn))
            imm = ((insn >> 10) & 0xFFF) << size
            addr = u(base + imm)
            rt = self.rd(insn)
            if opc == 0:
                if size == 0:
                    self.m.write(addr, bytes([self.get(rt) & 0xFF])); self.bump("strb")
                elif size == 3:
                    self.m.w64(addr, self.get(rt)); self.bump("str")
                else:
                    raise RuntimeError("store size=%d @0x%x" % (size, pc))
            else:
                if size == 0:
                    self.set(rt, int.from_bytes(self.m.read(addr, 1), "little")); self.bump("ldrb")
                elif size == 3:
                    self.set(rt, self.m.r64(addr)); self.bump("ldr")
                elif size == 1:
                    self.set(rt, int.from_bytes(self.m.read(addr, 2), "little")); self.bump("ldrh")
                else:
                    self.set(rt, int.from_bytes(self.m.read(addr, 4), "little")); self.bump("ldrsw")
            return

        # ---- 访存：imm9 家族（未缩放 / post-index / pre-index）----
        # 注意：imm9 在 bits 20:12，bits 11:10 是**寻址模式**（00 未缩放、01 post、
        # 11 pre、10 unprivileged）。把 bits 11:10 当成 imm9 的一部分、或者要求它们
        # 为 0，都会把 `str x0,[sp,#-16]!`（0xF81F0FE0，push）判成不认识的指令。
        if (insn & 0x3B000000) == 0x38000000:
            size = (insn >> 30) & 3
            opc = (insn >> 22) & 3
            mode = (insn >> 10) & 3
            base = self.get_sp(self.rn(insn))
            imm = self._sext((insn >> 12) & 0x1FF, 9)
            addr = base if mode == 1 else u(base + imm)     # 只有 post-index 用原 base
            rt = self.rd(insn)
            width = {0: 1, 1: 2, 2: 4, 3: 8}[size]
            if opc == 0:
                self.m.write(addr, (self.get(rt) & ((1 << (8 * width)) - 1))
                             .to_bytes(width, "little"))
                self.bump({1: "strb", 2: "strh", 4: "str", 8: "str"}[width])
            else:
                self.set(rt, int.from_bytes(self.m.read(addr, width), "little"))
                self.bump({1: "ldrb", 2: "ldrh", 4: "ldr", 8: "ldr"}[width])
            if mode in (1, 3):
                self.set_sp(self.rn(insn), u(base + imm))
            return

        # ---- 成对访存 stp/ldp（offset / pre-index / post-index，64 位与 32 位两种宽度）----
        # 编码的高 10 位同时编码「宽度 + 属类 + 寻址模式」，所以按 hi 查表最省事：
        #   0xA9xx… = 64 位，0x29xx… = 32 位；x9x0/x94 是 offset，x98/x9C 是 pre，
        #   x880/x8C0 是 post（注意 post 的位型落在 0xA88/0xA8C）。
        PAIR = {
            0xA9000000: (0, "off", 8),  0xA9800000: (0, "pre", 8),  0xA8800000: (0, "post", 8),
            0x29000000: (0, "off", 4),  0x29800000: (0, "pre", 4),  0x28800000: (0, "post", 4),
            0xA9400000: (1, "off", 8),  0xA9C00000: (1, "pre", 8),  0xA8C00000: (1, "post", 8),
            0x29400000: (1, "off", 4),  0x29C00000: (1, "pre", 4),  0x28C00000: (1, "post", 4),
        }
        hi = insn & 0xFFC00000
        if hi in PAIR:
            load, mode, esz = PAIR[hi]
            rt = self.rd(insn)
            rt2 = (insn >> 10) & 0x1F
            rn = self.rn(insn)
            imm = self._sext((insn >> 15) & 0x7F, 7) * esz
            base = self.get_sp(rn)
            addr = base if mode == "post" else u(base + imm)
            fmt = "<Q" if esz == 8 else "<I"
            mask = M64 if esz == 8 else 0xFFFFFFFF

            def ld(a):
                return struct.unpack(fmt, self.m.read(a, esz))[0]

            def st(a, v):
                self.m.write(a, struct.pack(fmt, u(v) & mask))

            if load:
                self.set(rt, ld(addr))
                self.set(rt2, ld(u(addr + esz)))
                self.bump("ldp")
            else:
                st(addr, self.get(rt))
                st(u(addr + esz), self.get(rt2))
                self.bump("stp")
            if mode in ("pre", "post"):
                self.set_sp(rn, u(base + imm))
            return

        # ---- 其它零散 ----
        if insn == 0xD503201F:
            return
        raise RuntimeError("unsupported instruction 0x%08x @ 0x%x" % (insn, pc))

    # ---------------- 辅助 ----------------
    @staticmethod
    def _sext(v, bits):
        if v >> (bits - 1):
            return v - (1 << bits)
        return v

    def _shifted(self, v, sh_type, amount, sf):
        mask = M64 if sf else 0xFFFFFFFF
        v &= mask
        if amount == 0:
            return v
        if sh_type == 0:
            return (v << amount) & mask
        if sh_type == 1:
            return v >> amount
        if sh_type == 2:
            sv = v - (1 << (64 if sf else 32)) if v >> (63 if sf else 31) else v
            return (sv >> amount) & mask
        return (v >> amount) | (v << ((64 if sf else 32) - amount)) & mask

    def _flags(self, a, b, r, sub, sf):
        w = 64 if sf else 32
        mask = M64 if sf else 0xFFFFFFFF
        if sub:
            c = 1 if a >= b else 0
            v = 1 if ((a ^ b) & (a ^ r) & (1 << (w - 1))) else 0
        else:
            c = 1 if r < a else 0
            v = 1 if (~(a ^ b) & (a ^ r) & (1 << (w - 1))) else 0
        n = 1 if r >> (w - 1) else 0
        z = 1 if (r & mask) == 0 else 0
        self.flags = (n, z, c, v)

    # ---------------- 系统调用（Linux aarch64 ABI：x8 = 号）----------------
    def _svc(self, imm):
        self.bump("svc")
        nr = self.x[8]
        a0, a1, a2 = self.x[0], self.x[1], self.x[2]
        if nr == 64:                                    # write
            data = self.m.read(a1, a2)
            fds = self.__dict__.setdefault("fds", {})
            if a0 in fds:
                fds[a0].write(data)
                fds[a0].flush()
            elif a0 == 1 or a0 == 2:
                self.stdout += data
            ret = a2
        elif nr == 63:                                  # read
            fds = self.__dict__.setdefault("fds", {})
            if a0 in fds:
                chunk = fds[a0].read(a2)
            elif hasattr(self.stdin, "read"):
                # 惰性读：调用方给的是文件对象（比如 sys.stdin.buffer）时，只在程序
                # 真的要读的时候才读 —— 否则 `ling run` 会在启动阶段就阻塞在 stdin 上。
                data = self.stdin.read(a2)
                chunk = data if isinstance(data, bytes) else (data or "").encode("utf-8")
            else:
                chunk = self.stdin[self.stdin_pos:self.stdin_pos + a2]
                self.stdin_pos += len(chunk)
            self.m.write(a1, chunk)
            ret = len(chunk)
        elif nr in (93, 94):                            # exit / exit_group
            raise Halt(a0 & 0xFF)
        elif nr == 172:                                 # getpid
            ret = 1234
        elif nr == 113:                                 # clock_gettime
            self.m.w64(a1, self.fake_ms // 1000)
            self.m.w64(u(a1 + 8), (self.fake_ms % 1000) * 1000000)
            ret = 0
        elif nr == 35:                                  # nanosleep
            sec = self.m.r64(a0)
            nsec = self.m.r64(u(a0 + 8))
            self.fake_ms += sec * 1000 + nsec // 1000000
            ret = 0
        elif nr == 56:                                  # openat（fs 模块用）
            path = self._cstr(a1)
            flags = a2
            mode = "wb" if (flags & 0x41) else "rb"
            try:
                f = open(path, mode)
            except OSError:
                ret = u(-2)                             # -ENOENT
            else:
                fds = self.__dict__.setdefault("fds", {})
                fd = 100 + len(fds)
                fds[fd] = f
                ret = fd
        elif nr == 57:                                  # close
            fds = self.__dict__.setdefault("fds", {})
            f = fds.pop(a0, None)
            if f:
                f.close()
            ret = 0
        else:
            raise RuntimeError("unsupported syscall %d" % nr)
        self.x[0] = u(ret)

    def _cstr(self, addr):
        out = bytearray()
        while True:
            b = self.m.read(addr, 1)
            if not b or b[0] == 0:
                break
            out += b
            addr = u(addr + 1)
        return out.decode("utf-8", "replace")


def load_elf(path):
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 2:
        raise SystemExit("%s 不是 ELF64" % path)
    e_machine = struct.unpack_from("<H", data, 18)[0]
    if e_machine != 183:
        raise SystemExit("%s 的 e_machine=%d（要 183=AArch64）" % (path, e_machine))
    e_entry, e_phoff = struct.unpack_from("<QQ", data, 24)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    segs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, _, p_offset, p_vaddr, _, p_filesz, p_memsz, _ = \
            struct.unpack_from("<IIQQQQQQ", data, off)
        if p_type == 1:
            segs.append((p_vaddr, p_offset, p_filesz, p_memsz))
    return data, e_entry, segs


def run_elf(path, prog_args, stdin=b"", verbose=False, max_insn=20_000_000):
    data, entry, segs = load_elf(path)
    mem = Mem()
    for vaddr, off, filesz, memsz in segs:
        if filesz:
            mem.write(vaddr, data[off:off + filesz])
        if memsz > filesz:
            mem.write(u(vaddr + filesz), b"\0" * (memsz - filesz))

    cpu = CPU(mem, stdin=stdin, verbose=verbose)
    stk = 0x7FFF0000
    base = u(stk - 0x2000)
    # 像真正的 exec 一样：argv[0] 是程序自己的路径，用户参数从 argv[1] 开始。
    # （漏掉 argv[0] 会让 args.get(0) 整体前移一位 —— 自举编译器就会把「产物路径」
    # 当成「源码路径」去读。）
    argv = [path] + list(prog_args)
    mem.w64(base, len(argv))
    for i, a in enumerate(argv):
        saddr = u(base + 0x1000 + i * 0x400)
        mem.write(saddr, a.encode("utf-8") + b"\0")
        mem.w64(u(base + 8 * (i + 1)), saddr)
    mem.w64(u(base + 8 * (len(argv) + 1)), 0)
    mem.w64(u(base + 8 * (len(argv) + 2)), 0)
    cpu.x[0] = len(argv)
    cpu.x[1] = u(base + 8)
    cpu.sp = base
    code = cpu.run(entry, max_insn)
    return code, cpu


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    stats = "--stats" in args
    args = [a for a in args if a != "--stats"]
    max_insn = 20_000_000
    if "--max-insn" in args:
        i = args.index("--max-insn")
        max_insn = int(args[i + 1])
        del args[i:i + 2]
    path, prog_args = args[0], args[1:]
    try:
        code, cpu = run_elf(path, prog_args, stdin=sys.stdin.buffer.read(),
                            max_insn=max_insn)
    except RuntimeError as e:
        sys.stderr.write("a64run: %s\n" % e)
        return 201
    sys.stdout.buffer.write(cpu.stdout)
    sys.stdout.flush()
    if stats:
        sys.stderr.write("a64run: %d 条指令, %d 次 svc\n" % (cpu.n, cpu.stats.get("svc", 0)))
        for k in sorted(cpu.stats, key=lambda k: -cpu.stats[k]):
            sys.stderr.write("   %-10s %d\n" % (k, cpu.stats[k]))
    return code


if __name__ == "__main__":
    sys.exit(main())
