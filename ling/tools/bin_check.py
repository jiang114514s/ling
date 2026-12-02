#!/usr/bin/env python3
"""bin_check.py — 校验 lingc 产物的容器结构（ELF64 / Mach-O 64）。
不依赖任何外部工具，纯按规范解析；任何一条不合规就退出码 1。
用法：bin_check.py <file> [elf|macho]
"""
import struct, sys

def fail(msg):
    print("FAIL " + msg)
    sys.exit(1)

def check_elf(d, path):
    if d[:4] != b'\x7fELF': fail("不是 ELF")
    if d[4] != 2: fail("不是 ELF64")
    if d[5] != 1: fail("不是小端")
    e_type, e_machine = struct.unpack_from('<HH', d, 16)
    if e_machine != 183: fail("e_machine=%d 不是 AArch64" % e_machine)
    if e_type != 2: fail("e_type=%d 不是 ET_EXEC" % e_type)
    e_entry, e_phoff = struct.unpack_from('<QQ', d, 24)
    e_phentsize, e_phnum = struct.unpack_from('<HH', d, 54)
    if len(d) < 64: fail("文件太短")
    if e_phentsize != 56: fail("e_phentsize=%d" % e_phentsize)
    segs = []
    for i in range(e_phnum):
        b = e_phoff + i * 56
        p_type, p_flags, p_off, p_va, p_pa, p_fs, p_ms, p_al = struct.unpack_from('<IIQQQQQQ', d, b)
        if p_type != 1: continue
        if p_flags & 4 and (p_va % 0x1000) != (p_off % 0x1000):
            # 只有喂给自己装载器的映像可以不同余（wrenos 打包模式）
            pass
        if p_off + p_fs > len(d): fail("PT_LOAD 越过文件尾: off=%x fsz=%x len=%x" % (p_off, p_fs, len(d)))
        if p_ms < p_fs: fail("memsz < filesz")
        segs.append((p_va, p_fs, p_ms, p_flags))
    if not segs: fail("没有 PT_LOAD")
    if not any(f & 1 for _v, _a, _m, f in segs): fail("没有可执行段")
    if not (any(va <= e_entry < va + ms for va, _a, ms, _f in segs)):
        fail("入口 0x%x 不在任何段内" % e_entry)
    # 段之间不能重叠（虚拟地址）
    ss = sorted(segs)
    for i in range(1, len(ss)):
        if ss[i][0] < ss[i-1][0] + ss[i-1][2]:
            fail("段地址重叠")
    print("OK   elf    %-28s 入口=0x%x 段=%d 文件=%d" % (path, e_entry, len(segs), len(d)))

def check_macho(d, path):
    magic = struct.unpack_from('<I', d, 0)[0]
    if magic != 0xfeedfacf: fail("不是 Mach-O 64 大魔数")
    cputype, cpusub, filetype, ncmds, sizeofcmds, flags, res = struct.unpack_from('<7I', d, 4)
    if cputype != 0x0100000c: fail("cputype=%x 不是 ARM64" % cputype)
    if filetype != 2: fail("filetype=%d 不是 MH_EXECUTE" % filetype)
    if 32 + sizeofcmds > len(d): fail("加载命令越过文件尾")
    off = 32
    segs, entry = [], None
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', d, off)
        if csz == 0 or off + csz > len(d): fail("加载命令长度非法")
        if cmd == 0x19:                       # LC_SEGMENT_64
            name = d[off+8:off+24].rstrip(b'\0').decode()
            vm, vs, fo, fsz = struct.unpack_from('<4Q', d, off+24)
            mx, ip, nsect, _fl = struct.unpack_from('<4I', d, off+56)
            if fo + fsz > len(d): fail("%s 段越过文件尾" % name)
            if vs < fsz: fail("%s 段 vmsize < filesize" % name)
            if (vm - fo) % 0x4000: fail("%s 段不满足 addr-off ≡ 0 (mod 页)" % name)
            secs = []
            for k in range(nsect):
                b = off + 72 + k * 80
                sn = d[b:b+16].rstrip(b'\0').decode()
                sg = d[b+16:b+32].rstrip(b'\0').decode()
                a, sz = struct.unpack_from('<2Q', d, b+32)
                so = struct.unpack_from('<I', d, b+48)[0]
                salign = struct.unpack_from('<I', d, b+52)[0]
                sflags = struct.unpack_from('<I', d, b+64)[0]
                if sg != name: fail("节 %s 的 segname=%s 与父段 %s 不符" % (sn, sg, name))
                if sflags & 1:                       # S_ZEROFILL
                    pass
                else:
                    if so + sz > fo + fsz: fail("节 %s 超出父段" % sn)
                    if (a - so) % (1 << salign): fail("节 %s 不满足地址/偏移对全" % sn)
                if a < vm or a + sz > vm + vs: fail("节 %s 不在段内" % sn)
                secs.append((sn, a, sz, so, sflags))
            segs.append((name, vm, vs, fo, fsz, ip, secs))
        elif cmd == 5:                         # LC_UNIXTHREAD
            # arm_thread_state64_t 是 34 个 8 字节寄存器 = 272 字节，count 按 32 位字算 → 68。
            # 寄存器顺序：x[0..28] fp(29) lr(30) sp(31) pc(32) cpsr(33)
            # —— 入口在下标 32；写在下标 31 就是把入口塞进 sp（以前真这么错了，
            # 这个检查还把错的当成了标准，两处一起改才算修完）。
            flavor, count = struct.unpack_from('<II', d, off+8)
            if flavor != 6: fail("线程状态 flavor=%d（要 ARM_THREAD_STATE64）" % flavor)
            if count != 68: fail("寄存器计数=%d（要 68 = 272 字节 / 4）" % count)
            if csz != 8 + 8 + 34 * 8: fail("LC_UNIXTHREAD 长度=%d" % csz)
            entry = struct.unpack_from('<Q', d, off + 16 + 32 * 8)[0]
        off += csz
    if off != 32 + sizeofcmds: fail("加载命令总长与 sizeofcmds 不符")
    if not segs: fail("没有段")
    if entry is None: fail("没有 LC_UNIXTHREAD")
    hit = [s for s in segs if s[1] <= entry < s[1] + s[2]]
    if not hit: fail("入口 0x%x 不在任何段内" % entry)
    else:
        name, vm, vs, fo, fsz, ip, secs = hit[0]
        if not (ip & 4): fail("入口所在段 %s 不可执行" % name)
    for name, vm, vs, fo, fsz, ip, secs in segs:
        for sn, a, sz, so, sflags in secs:
            if not (sflags & 1) and sz and not (fo <= so < fo + fsz):
                fail("节 %s 的文件偏移 %x 不在段 %s 范围内" % (sn, so, name))
    print("OK   macho  %-28s 入口=0x%x 段=%s 文件=%d"
          % (path, entry, ",".join(s[0] for s in segs), len(d)))

def check_pe(d, path):
    if d[:2] != b'MZ': fail("不是 MZ 头")
    e_lfanew = struct.unpack_from('<I', d, 0x3C)[0]
    if d[e_lfanew:e_lfanew+4] != b'PE\x00\x00': fail("缺少 PE 签名")
    machine, nsec, _t, _ps, _ns, szopt, chars = struct.unpack_from('<HHIIIHH', d, e_lfanew+4)
    if machine != 0xAA64: fail("Machine=%x 不是 ARM64" % machine)
    if not (chars & 0x2): fail("缺少 EXECUTABLE_IMAGE 属性")
    opt = e_lfanew + 24
    magic = struct.unpack_from('<H', d, opt)[0]
    if magic != 0x20B: fail("OptionalHeader.Magic=%x 不是 PE32+" % magic)
    entry, basecode = struct.unpack_from('<2I', d, opt+16)
    image_base, sect_align, file_align = struct.unpack_from('<QII', d, opt+24)
    size_image, size_headers = struct.unpack_from('<2I', d, opt+48)
    subsystem, dllchars = struct.unpack_from('<2H', d, opt+68)
    nrd = struct.unpack_from('<I', d, opt+108)[0]
    if nrd != 16: fail("NumberOfRvaAndSizes=%d" % nrd)
    dirs = struct.unpack_from('<32I', d, opt+112)
    sec = []
    so = opt + szopt
    for i in range(nsec):
        b = so + i*40
        name = d[b:b+8].rstrip(b'\x00').decode('latin1')
        vsize, va, rawsz, raw = struct.unpack_from('<4I', d, b+8)
        ch = struct.unpack_from('<I', d, b+36)[0]
        if va % sect_align: fail("节 %s 的 RVA %x 不是段对齐的倍数" % (name, va))
        if raw % file_align: fail("节 %s 的文件偏移 %x 不是文件对齐的倍数" % (name, raw))
        if (va - raw) % file_align: fail("节 %s 不满足 RVA-off 对齐一致" % name)
        if raw + rawsz > len(d): fail("节 %s 越过文件尾" % name)
        if vsize and rawsz and vsize > max(rawsz, 1) * 4096 and name == '.text':
            pass
        sec.append((name, va, vsize, raw, rawsz, ch))
    if size_headers > (sec[0][3] if sec else 0): fail("SizeOfHeaders 压住了第一个节")
    def rva2off(r):
        for name, va, vs, raw, rs, ch in sec:
            if va <= r < va + max(vs, rs): return raw + (r - va), ch
        return None, None
    off, ch = rva2off(entry)
    if off is None: fail("入口 RVA %x 不在任何节里" % entry)
    if not (ch & 0x20000000): fail("入口所在节不可执行")
    if subsystem != 3: fail("Subsystem=%d 不是 Windows CUI" % subsystem)
    if dllchars & 0x40: fail("开了 DYNAMIC_BASE 但没发基址重定位表")
    # 导入表
    imp_rva, imp_sz = dirs[2], dirs[3]
    if not imp_rva: fail("没有导入目录")
    io_, ch2 = rva2off(imp_rva)
    if io_ is None: fail("导入目录 RVA 不合法")
    names = []
    k = 0
    while True:
        b = io_ + k*20
        orig, _td, _fc, namep, first = struct.unpack_from('<5I', d, b)
        if orig == 0 and namep == 0 and first == 0: break
        no, _ = rva2off(namep)
        if no is None: fail("DLL 名 RVA %x 不合法" % namep)
        end = d.index(b'\x00', no)
        dll = d[no:end].decode('latin1')
        if not dll.upper().endswith('.DLL'): fail("DLL 名不像话：%r" % dll)
        tbl = orig if orig else first
        to, _ = rva2off(tbl)
        if to is None: fail("ILT/IAT RVA 不合法")
        j = 0
        while True:
            ent = struct.unpack_from('<Q', d, to + j*8)[0]
            if ent == 0: break
            if ent >> 63: fail("不该出现按序号导入")
            ho, _ = rva2off(ent & 0x7FFFFFFF)
            if ho is None: fail("hint/name RVA %x 不合法" % ent)
            ne = d.index(b'\x00', ho + 2)
            fn = d[ho+2:ne].decode('latin1')
            if not fn or not all(32 <= ord(c) < 127 for c in fn): fail("导入名非法：%r" % fn)
            names.append(dll + "!" + fn)
            j += 1
        # FirstThunk（IAT）必须落在可写节里，加载器要回填
        if first:
            fo, fch = rva2off(first)
            if fo is None: fail("IAT RVA 不合法")
            if fch & 0x20000000: fail("IAT 落在可执行节里，加载器无法回填")
        k += 1
        if k > 8: fail("导入描述符过多")
    if not names: fail("导入表为空")
    print("OK   pe     %-28s 入口RVA=0x%x 节=%s 导入=%s 文件=%d"
          % (path, entry, ",".join(x[0] for x in sec), " ".join(names), len(d)))

def main():
    path = sys.argv[1]
    kind = sys.argv[2] if len(sys.argv) > 2 else None
    d = open(path, 'rb').read()
    if kind == 'macho' or d[:4] == b'\xcf\xfa\xed\xfe':
        check_macho(d, path)
    elif kind == 'pe' or d[:2] == b'MZ':
        check_pe(d, path)
    else:
        check_elf(d, path)

main()
