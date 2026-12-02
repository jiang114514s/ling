#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""macho_sign_check.py — 按 Apple 规范校验 Mach-O 的 ad-hoc 代码签名与入口线程状态。

不依赖任何外部工具，纯按 cs_blobs.h / loader.h / mach-o 的字段定义回读；
任何一条不合规就退出码 1。用法：
    macho_sign_check.py <文件|glob> [<文件|glob> ...]
    macho_sign_check.py build/_sign_check/*.macho
    macho_sign_check.py build/_sign_check            # 目录 → 检查其中每个文件

退出码：0 = 全部通过（或全部为「未签名」跳过），1 = 至少一条 FAIL，2 = 用法错。

════════════════════════════════════════════════════════════════════════════
规格（本脚本的判定依据，来自 Apple 公开头文件；lingc 的偏差见文末映射表）
════════════════════════════════════════════════════════════════════════════

── 1. CS_SuperBlob（cs_blobs.h，大端，packed）──────────────────────────────
    +0  u32 magic    = 0xFADE0CC0 (CSMAGIC_EMBEDDED_SIGNATURE)
    +4  u32 length   = 整个 SuperBlob 的字节数（12 + 8*count + 各 blob）
    +8  u32 count    = 索引项个数；ad-hoc 至少 1
    +12 { u32 type; u32 offset; } index[count]        // 每项 8 字节，没有 size 字段
    type 用 CSSLOT_*：0 = CSSLOT_CODEDIRECTORY，offset 是相对 SuperBlob 起点的偏移。
    ad-hoc 的最小合法布局（codesign -f - 的产物就是这个形状）：
        count = 1
        index[0] = { type: 0, offset: 20 }
        +20 起紧跟 CodeDirectory，因此 superblob.length == 20 + cd.length
    注意：整个 blob 里除了 12 + 8*count 的头和 index 指到的东西，不该有任何
    其它字节；多出来的字节必须自己是一条被 index 索引的 blob（magic + length）。

── 2. CS_CodeDirectory（cs_blobs.h，大端，packed）─────────────────────────
    +0  u32 magic         = 0xFADE0C02 (CSMAGIC_CODEDIRECTORY)
    +4  u32 length        = 整个 CD blob 的长度（含特殊槽与代码槽）
    +8  u32 version       = 版本，决定后面哪些字段存在（见下表）
    +12 u32 flags         = CS_ADHOC(0x2) 必须置位；CS_VALID(0x1) 是内存态，不落盘
    +16 u32 hashOffset    = 第 0 号「代码槽」相对 CD 起点的偏移
    +20 u32 identOffset   = 标识字符串偏移（ad-hoc 可以为 0）
    +24 u32 nSpecialSlots = 特殊槽个数（槽号是负数，紧贴在 hashOffset 之前倒着排）
    +28 u32 nCodeSlots    = 代码槽个数 = ceil(codeLimit / pageSize)
    +32 u32 codeLimit     = 参与哈希的文件字节数（从文件偏移 0 起算）
    +36 u8  hashSize      = 摘要宽度（SHA-256 = 32）
    +37 u8  hashType      = 1=SHA1, 2=SHA256, 3=SHA256 截断 20 字节, 4=SHA384
    +38 u8  platform      = 0（非平台二进制）
    +39 u8  pageSize      = log2(页大小)，0 表示「整文件一槽」
    +40 u32 spare2        = 0
    版本扩展（cs_blobs.h 的 CS_SUPPORTS*，不满足版本条件时这些字段不存在）：
        0x20100 → scatterOffset(u32)
        0x20200 → teamOffset(u32)
        0x20300 → spare3(u32) + codeLimit64(u64)
        0x20400 → execSegBase(u64) + execSegLimit(u64) + execSegFlags(u64)
        0x20500 → runtime(u32) + preEncryptOffset(u32)
        0x20600 → linkage* 五个字段
    头部定长：0x20001=44, 0x20100=48, 0x20200=52, 0x20300=64,
              0x20400=88, 0x20500=96, 0x20600=108
    现行 ld64 / codesign 写 version=0x20400、头部 88 字节、pageSize=12（4 KiB）
    或 14（Apple Silicon 的 16 KiB 页）、hashType=2、hashSize=32。

── 3. 槽位排布（这是「CodeDirectory 到底长什么样」的全部）──────────────────
    [ origin , origin+hashOffset )                        头 + 标识/团队字符串
    [ origin+hashOffset-nSpecial*hashSize , origin+hashOffset )  特殊槽
        特殊槽按槽号从 -1 向 -nSpecial 递增排列，槽 -1 紧贴 hashOffset 之前；
        槽 -1 是「CDHash 槽」，内容为 CD 自身的哈希（计算时该槽填 0）。
        因此必须满足 origin+hashOffset-nSpecial*hashSize >= origin+hdr，
        即特殊槽不得压到头部字段上。
    [ origin+hashOffset , origin+hashOffset+nCodeSlots*hashSize )  代码槽
        page 0 的摘要放在 origin+hashOffset 起 32 字节，page 1 接在后面，
        步长就是 hashSize（不是别的数）。
    cd.length == hashOffset + nCodeSlots*hashSize（特殊槽在 hashOffset 之前，
    不额外占长度）。

── 4. 每页摘要怎么算（ubc_subr.c 的 cs_validate_page 口径）─────────────────
    page i 覆盖文件区间 [ i*pg , min((i+1)*pg, codeLimit) )，pg = 1<<pageSize；
    区间不足一页时补 0 到整页再求摘要（补的是 0 字节，不是缩短摘要的输入）。
    codeLimit 本身可以不是页的整数倍，最后一页就是这么补齐的。
    CDHash = hash(整个 CD blob，其中 CDHash 自己的 32 字节按 0 计)。

── 5. LC_CODE_SIGNATURE（loader.h）────────────────────────────────────────
    cmd = 0x1D, cmdsize = 16, u32 dataoff, u32 datasize（两者都是 32 位）。
    dataoff+datasize 必须 <= 文件长度；并且这段必须落在某个 __LINKEDIT 段的
    [fileoff, fileoff+filesize) 里 —— codesign / AMFI 是从 __LINKEDIT 里找签名
    的，签名数据在别的段里（或没有 __LINKEDIT）会被判成没有签名。
    惯例：dataoff == codeLimit，且 dataoff 是页对齐的。

── 6. LC_UNIXTHREAD（arm64）──────────────────────────────────────────────
    cmd = 0x5, cmdsize = 8 + 8 + 272 = 288
    payload: u32 flavor = 6 (ARM_THREAD_STATE64), u32 count = 68
    count 的单位是 32 位字：sizeof(arm_thread_state64_t) = 272 字节 = 68 个字。
    arm_thread_state64_t 的布局（下标是 u64 序号）：
        0..28 = x0..x28, 29 = fp(x29), 30 = lr(x30), 31 = sp(x31),
        32 = pc, 33 = cpsr(低 32 位) + pad(高 32 位)
    入口地址写 pc，即下标 32；下标 31 是栈指针，写错地方内核就从 0 开始跑。

── 7. 摘要实现本身的硬约束 ───────────────────────────────────────────────
    本脚本用 hashlib 重算，所以实现必须与标准 SHA-256 逐位一致。注意
    CodeDirectory 的长度几乎永远不是 64 的倍数（88+32+n*32 ≡ 16 (mod 64)），
    最后一页也可能不足 4096；补长（先 0x80、补到 56 mod 64、末尾 8 字节长度）
    和长度字段只要错一处，CDHash / 页哈希就会整体对不上。

════════════════════════════════════════════════════════════════════════════
对照 src/lingc.c 的偏差 → 应改成什么
（本脚本只报告、不改代码；这些偏差就是下面 FAIL 行的来源。
  行号按 2026-12-01 的 src/lingc.c：ad-hoc 签名块在 4291-4391，
  sha256_page 在 4186-4197，LC_UNIXTHREAD 在 4262-4265。）
────────────────────────────────────────────────────────────────────────────
   4151  sha256_final 的
         pad_len = 64-(left%64)          → 只有 len%64==0 时才等于标准补长；
                                            应为 (left<56) ? 56-left
                                            : 120-left（先补 0x80 再补到
                                            56 mod 64，最后 8 字节长度）
   4186  sha256_page 用 buf[4096] 且
         `if (start > 4096)` 就只算全 0 页 → 按 1<<pageSize 分配缓冲、按页 memcpy：
                                            0..4095 之外不是「整页 0」
   4189  n 上限写死 4096                 → 1<<pageSize
   4306  sig_off 用 align_up 后再退回 total → 直接 dataoff = codeLimit（不必对齐）
   4310  npages = total/pg（向下取整）     → ceil(total/pg)，最后一页补 0
   4312  cd_size = 144+npages*64          → hdr + nSpecial*32 + nCodeSlots*32
   4314  blob_size = 16+8+cd_size+slot    → 8 + cd.length（blob 头 8 字节）
   4315  sig_size 由公式算、不落字节        → 以实际写出的字节数为准
   4318  0x581D93C47F670000 / 16         → 按 §1 写 {magic=0xFADE0CC0,
                                            length=20+cd.length, count=1,
                                            index[0]={0,20}}
   4322  0xFADE0CC0 + 长度               → 这是 SuperBlob 的魔数，CodeDirectory
                                            要用 0xFADE0C02，且长度从头算
   4330  17 个 u64 当 17 个字段           → 头字段是 u32/u8 紧排（§2），
                                            0x20400 版本头只有 88 字节
   4331  magic=1                         → 0xFADE0C02
   4333  version=0x20000                 → 0x20400（或基线 0x20001）
   4334  flags=1                         → 0x2 (CS_ADHOC)
   4335  hashOffset=144                  → hdr(88) + nSpecial*hashSize
   4340  hashSize=64                     → 32（SHA-256）
   4341  hashType=0                      → 2 (CS_HASHTYPE_SHA256)
   4343  pageSize=12（但按 16 KiB 切页）  → 与切页口径一致（16 KiB 用 14）
   4345  scatterOffset=32                 → 0（没有 scatter 向量）
   4350  CDHash 占位在本体 +136            → 特殊槽必须 >= origin+hdr（88）
   4367  slot = i*32+1                    → 代码槽就是 i（0..nCodeSlots-1）
   4370  origin+144+slot*64               → origin+hashOffset+i*hashSize
   4376  CDHash 写在本体 +112              → origin+hashOffset-hashSize
   4263  LC_UNIXTHREAD count=34           → 68（272/4 个 32 位字）
   4265  entry 写在 i==31 槽               → i==32（31 是 sp），count=68
════════════════════════════════════════════════════════════════════════════
"""

import glob
import hashlib
import os
import sys

# ── Mach-O 常量 ────────────────────────────────────────────────────────────
MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
MH_EXECUTE = 2
LC_SEGMENT_64 = 0x19
LC_UNIXTHREAD = 0x5
LC_CODE_SIGNATURE = 0x1D
VM_PROT_EXECUTE = 0x4

# ── 代码签名常量（cs_blobs.h）─────────────────────────────────────────────
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSSLOT_CODEDIRECTORY = 0
CS_ADHOC = 0x2
CS_HASHTYPE_SHA1 = 1
CS_HASHTYPE_SHA256 = 2
CS_HASHTYPE_SHA256_TRUNCATED = 3
CS_HASHTYPE_SHA384 = 4
HASH_LEN = {
    CS_HASHTYPE_SHA1: 20,
    CS_HASHTYPE_SHA256: 32,
    CS_HASHTYPE_SHA256_TRUNCATED: 20,
    CS_HASHTYPE_SHA384: 48,
}
HASHTYPE_NAME = {
    1: "SHA1",
    2: "SHA256",
    3: "SHA256-truncated",
    4: "SHA384",
}
CD_VERSION_NAMES = {
    0x20001: "基线",
    0x20100: "supports scatter",
    0x20200: "supports teamID",
    0x20300: "supports codeLimit64",
    0x20400: "supports execSeg",
    0x20500: "supports runtime",
    0x20600: "supports linkage",
}
ARM_THREAD_STATE64 = 6
ARM_THREAD_STATE64_COUNT = 68        # 272 字节 / 4
ARM_THREAD_STATE64_SIZE = 272

# lingc 早期把每个 CodeDirectory 字段都按 8 字节大端写；兼容解码用这个顺序
CD_U64_FIELDS = (
    "magic", "length", "version", "flags", "hashOffset", "identOffset",
    "nSpecialSlots", "nCodeSlots", "codeLimit", "hashSize", "hashType",
    "platform", "pageSize", "spare2", "scatterOffset", "teamOffset", "spare3",
)


# ── 小工具 ────────────────────────────────────────────────────────────────
def u8(d, o):
    return d[o] if 0 <= o < len(d) else None


def u32b(d, o):
    if o < 0 or o + 4 > len(d):
        return None
    return int.from_bytes(d[o:o + 4], 'big')


def u64b(d, o):
    if o < 0 or o + 8 > len(d):
        return None
    return int.from_bytes(d[o:o + 8], 'big')


def u32l(d, o):
    if o < 0 or o + 4 > len(d):
        return None
    return int.from_bytes(d[o:o + 4], 'little')


def u64l(d, o):
    if o < 0 or o + 8 > len(d):
        return None
    return int.from_bytes(d[o:o + 8], 'little')


def hx(v):
    return "None" if v is None else "0x%x" % v


def cd_header_size(version):
    """CodeDirectory 头部在给定版本下的字节数（cs_blobs.h 的 end_* 分界）。"""
    if version is None or version < 0x20001:
        return None
    size = 44
    for v, s in ((0x20100, 48), (0x20200, 52), (0x20300, 64),
                 (0x20400, 88), (0x20500, 96), (0x20600, 108)):
        if version >= v:
            size = s
    return size


class Checker:
    """收集一个文件的检查结果，按 OK/FAIL 逐条打印。"""

    def __init__(self, path):
        self.path = path
        self.fails = 0
        self.skipped = False

    def ok(self, item, detail=""):
        print("OK   %-30s %s" % (item, detail))

    def fail(self, item, detail=""):
        self.fails += 1
        print("FAIL %-30s %s" % (item, detail))

    def info(self, msg):
        print("INFO %-30s %s" % ("", msg))

    def skip(self, msg):
        self.skipped = True
        print("SKIP %s" % msg)


# ── Mach-O 头 / 加载命令 ──────────────────────────────────────────────────
def parse_load_commands(d, ck):
    """返回 (segments, codesig, thread)；解析不动就返回 None。"""
    magic = u32l(d, 0)          # Mach-O 头是小端；只有代码签名结构是大端
    if magic != MH_MAGIC_64:
        ck.fail("macho.magic",
                "0x%08x 不是 MH_MAGIC_64(0x%x)，不是小端 Mach-O 64"
                % (magic if magic is not None else 0, MH_MAGIC_64))
        return None
    cputype = u32l(d, 4)
    filetype = u32l(d, 12)
    ncmds = u32l(d, 16)
    sizeofcmds = u32l(d, 20)
    if cputype != CPU_TYPE_ARM64 or filetype != MH_EXECUTE:
        ck.fail("macho.header",
                "cputype=0x%x filetype=%s（要 ARM64 / MH_EXECUTE）"
                % (cputype or 0, filetype))
    else:
        ck.ok("macho.header",
              "ARM64 MH_EXECUTE ncmds=%d sizeofcmds=%d" % (ncmds, sizeofcmds))
    if 32 + (sizeofcmds or 0) > len(d):
        ck.fail("macho.loadcmds", "加载命令越过文件尾")
        return None
    segs = []
    codesig = None
    thread = None
    off = 32
    for _ in range(ncmds or 0):
        if off + 8 > len(d):
            ck.fail("macho.loadcmds", "第 %d 条命令越过文件尾" % (len(segs),))
            return None
        cmd = u32l(d, off)
        csz = u32l(d, off + 4)
        if not csz or off + csz > len(d):
            ck.fail("macho.loadcmds", "cmd=0x%x 的 cmdsize=%s 非法" % (cmd, csz))
            return None
        if cmd == LC_SEGMENT_64:
            name = d[off + 8:off + 24].rstrip(b'\0').decode('latin1')
            segs.append({
                "name": name,
                "vmaddr": u64l(d, off + 24),
                "vmsize": u64l(d, off + 32),
                "fileoff": u64l(d, off + 40),
                "filesize": u64l(d, off + 48),
                "maxprot": u32l(d, off + 56),
                "initprot": u32l(d, off + 60),
            })
        elif cmd == LC_CODE_SIGNATURE:
            codesig = {
                "cmdsize": csz,
                "dataoff": u32l(d, off + 8),
                "datasize": u32l(d, off + 12),
            }
        elif cmd == LC_UNIXTHREAD:
            thread = {
                "cmdsize": csz,
                "flavor": u32l(d, off + 8),
                "count": u32l(d, off + 12),
                "payload": off + 16,
                "payload_len": csz - 16,
            }
        off += csz
    if segs:
        ck.ok("macho.segments", " ".join(
            "%s(foff=%s fsz=%s)" % (s["name"], hx(s["fileoff"]), hx(s["filesize"]))
            for s in segs))
    return segs, codesig, thread


# ── CodeDirectory 视图 ────────────────────────────────────────────────────
def view_spec_cd(d, origin):
    """按 cs_blobs.h 的 u32/u8 紧排解析。"""
    v = {
        "kind": "spec",
        "origin": origin,
        "magic": u32b(d, origin + 0),
        "length": u32b(d, origin + 4),
        "version": u32b(d, origin + 8),
        "flags": u32b(d, origin + 12),
        "hashOffset": u32b(d, origin + 16),
        "identOffset": u32b(d, origin + 20),
        "nSpecialSlots": u32b(d, origin + 24),
        "nCodeSlots": u32b(d, origin + 28),
        "codeLimit": u32b(d, origin + 32),
        "hashSize": u8(d, origin + 36),
        "hashType": u8(d, origin + 37),
        "platform": u8(d, origin + 38),
        "pageSize": u8(d, origin + 39),
        "spare2": u32b(d, origin + 40),
    }
    v["hdr"] = cd_header_size(v["version"])
    return v


def view_legacy_cd(d, base):
    """兼容解码：lingc 把每个字段按 8 字节大端写（17 个字段 = 136 字节）。"""
    v = {"kind": "legacy", "origin": base - 16, "fields_base": base,
         "hdr": 17 * 8}                 # 它自己的「头部」就是这 136 字节
    for i, name in enumerate(CD_U64_FIELDS):
        v[name] = u64b(d, base + i * 8)
    return v


def find_cd(d, dataoff, blob_len, ck, index):
    """优先按 SuperBlob.index 找 CodeDirectory；找不到再按 lingc 的旧布局兜底。"""
    for etype, eoff in index:
        if etype == CSSLOT_CODEDIRECTORY:
            cand = dataoff + eoff
            if u32b(d, cand) == CSMAGIC_CODEDIRECTORY:
                return view_spec_cd(d, cand)
    # 兜底 1：在 blob 前 128 字节里扫 CSMAGIC_CODEDIRECTORY
    for p in range(dataoff, min(dataoff + 128, len(d) - 3)):
        if u32b(d, p) == CSMAGIC_CODEDIRECTORY:
            return view_spec_cd(d, p)
    # 兜底 2：lingc 现有布局 —— SuperBlob 16 字节后跟 16 字节「blob 头」，
    # 再跟 17 个 8 字节字段。找第一个 u64 == 1（它把 magic 写成了 1）。
    for p in range(dataoff, min(dataoff + 65, len(d) - 7), 8):
        if u64b(d, p) == 1:
            return view_legacy_cd(d, p)
    ck.fail("cd.magic", "blob 内找不到 CSMAGIC_CODEDIRECTORY(0x%x)"
            % CSMAGIC_CODEDIRECTORY)
    return None


# ── 主校验 ────────────────────────────────────────────────────────────────
def check_macho(d, path):
    ck = Checker(path)
    parsed = parse_load_commands(d, ck)
    if parsed is None:
        return ck
    segs, codesig, thread = parsed

    if codesig is None:
        ck.skip("未签名")
        ck.info("没有 LC_CODE_SIGNATURE：ad-hoc 签名不存在，不做签名校验")
        return ck

    check_codesig(d, ck, segs, codesig)
    check_thread(d, ck, segs, thread)
    return ck


def check_codesig(d, ck, segs, codesig):
    dataoff = codesig["dataoff"]
    datasize = codesig["datasize"]
    if codesig["cmdsize"] != 16:
        ck.fail("codesig.lc", "cmdsize=%d（LC_CODE_SIGNATURE 固定 16）"
                % codesig["cmdsize"])
    else:
        ck.ok("codesig.lc", "dataoff=%d(0x%x) datasize=%d"
              % (dataoff, dataoff, datasize))

    end = dataoff + datasize
    if end > len(d):
        ck.fail("codesig.range",
                "dataoff+datasize=%d 越过文件尾 %d（缺 %d 字节）"
                % (end, len(d), end - len(d)))
    else:
        ck.ok("codesig.range", "签名区 [%d,%d) 在文件内" % (dataoff, end))

    # 签名数据必须落在 __LINKEDIT 里
    linkedit = [s for s in segs if s["name"] == "__LINKEDIT"]
    if not linkedit:
        ck.fail("codesig.linkedit",
                "没有 __LINKEDIT 段（codesign/AMFI 从 __LINKEDIT 找签名）")
    else:
        hit = [s for s in linkedit
               if s["fileoff"] <= dataoff
               and end <= s["fileoff"] + s["filesize"]]
        if hit:
            ck.ok("codesig.linkedit", "签名区在 %s 内" % hit[0]["name"])
        else:
            ck.fail("codesig.linkedit",
                    "签名区 [%d,%d) 不在任何 __LINKEDIT 段内" % (dataoff, end))

    blob_end = min(end, len(d))
    # ── SuperBlob ──
    sb = dataoff
    sb_magic = u32b(d, sb)
    if sb_magic == CSMAGIC_EMBEDDED_SIGNATURE:
        ck.ok("superblob.magic", "0xfade0cc0")
    else:
        ck.fail("superblob.magic",
                "%s（要 CSMAGIC_EMBEDDED_SIGNATURE=0xfade0cc0）" % hx(sb_magic))
    sb_len = u32b(d, sb + 4)
    count = u32b(d, sb + 8)
    if sb_len == datasize:
        ck.ok("superblob.length", "%d == datasize" % sb_len)
    else:
        ck.fail("superblob.length",
                "%s（要 == datasize=%d 且 12+8*count <= length）"
                % (hx(sb_len), datasize))
    index = []
    if count is None or count == 0:
        ck.fail("superblob.count",
                "%s（至少 1，且 index[0].type 必须是 CSSLOT_CODEDIRECTORY）"
                % hx(count))
    elif 12 + 8 * count > datasize:
        ck.fail("superblob.count",
                "count=%d 需要 %d 字节 index，超出 datasize=%d"
                % (count, 12 + 8 * count, datasize))
    else:
        ck.ok("superblob.count", "%d 个索引项" % count)
        for i in range(count):
            p = sb + 12 + 8 * i
            etype = u32b(d, p)
            eoff = u32b(d, p + 4)
            index.append((etype, eoff))
            if etype is None or eoff is None or eoff >= datasize:
                ck.fail("superblob.index[%d]" % i,
                        "type=%s offset=%s 越界" % (hx(etype), hx(eoff)))
            elif etype == CSSLOT_CODEDIRECTORY:
                if u32b(d, dataoff + eoff) == CSMAGIC_CODEDIRECTORY:
                    ck.ok("superblob.index[%d]" % i,
                          "type=0 (CSSLOT_CODEDIRECTORY) offset=%d" % eoff)
                else:
                    ck.fail("superblob.index[%d]" % i,
                            "type=0 但 offset=%d 处不是 CSMAGIC_CODEDIRECTORY"
                            % eoff)
            else:
                ck.info("index[%d] type=%s offset=%s（本脚本只认 0）"
                        % (i, hx(etype), hx(eoff)))

    # ── CodeDirectory ──
    cd = find_cd(d, dataoff, datasize, ck, index)
    if cd is None:
        return
    origin = cd["origin"]
    if cd["kind"] == "legacy":
        ck.info("按 lingc 旧布局兼容解码 CodeDirectory（每字段 8 字节大端，"
                "本体 @%d，字段 @%d）" % (origin, cd["fields_base"]))
        print_cd_fields(cd)

    if cd["kind"] == "spec":
        ck.ok("cd.layout", "u32/u8 紧排，头部 %d 字节（version 表）"
              % (cd_header_size(cd["version"]) or 0))
    else:
        ck.fail("cd.layout",
                "17 个字段各按 8 字节大端写（共 136 字节）；规范是 u32/u8 紧排，"
                "0x20400 版头部 88 字节")

    if cd["magic"] == CSMAGIC_CODEDIRECTORY:
        ck.ok("cd.magic", "0xfade0c02")
    else:
        ck.fail("cd.magic", "%s（要 CSMAGIC_CODEDIRECTORY=0xfade0c02）"
                % hx(cd["magic"]))

    version = cd["version"]
    hdr = cd["hdr"]
    if version in CD_VERSION_NAMES:
        ck.ok("cd.version", "0x%x（%s，头部 %d 字节）"
              % (version, CD_VERSION_NAMES[version], hdr))
    else:
        ck.fail("cd.version", "%s 不是已定义版本（基线 0x20001=44 字节，"
                "现行 ld64 写 0x20400=88 字节）" % hx(version))

    flags = cd["flags"] or 0
    if flags & CS_ADHOC:
        ck.ok("cd.flags", "0x%x 含 CS_ADHOC" % flags)
    else:
        ck.fail("cd.flags", "0x%x 缺 CS_ADHOC(0x2)：内核会当成「有证书的签名」"
                "去校验" % flags)

    hs = cd["hashSize"]
    ht = cd["hashType"]
    want_hs = HASH_LEN.get(ht)
    if ht in HASHTYPE_NAME and hs == want_hs:
        ck.ok("cd.hash", "hashType=%d(%s) hashSize=%d"
              % (ht, HASHTYPE_NAME[ht], hs))
    else:
        ck.fail("cd.hashtype", "%s（要 2 = CS_HASHTYPE_SHA256）"
                % (ht if ht is not None else "None"))
        ck.fail("cd.hashsize", "hashSize=%s，hashType=%s → 摘要宽度应为 %d 字节"
                % (hs if hs is not None else "None",
                   HASHTYPE_NAME.get(ht, ht), want_hs or 32))

    ps = cd["pageSize"]
    if ps is None or not (9 <= ps <= 16):
        ck.fail("cd.pagesize",
                "pageSize=%s 不是合法 log2 页大小（9..16；常见 12=4 KiB / "
                "14=16 KiB）%s"
                % (hx(ps) if ps is None or ps > 255 else ps,
                   "，该 4 字节字段被 CDHash 覆盖了" if ps is not None and ps > 255
                   else ""))
    else:
        ck.ok("cd.pagesize", "2^%d = %d 字节" % (ps, 1 << ps))

    code_limit = cd["codeLimit"]
    ns = cd["nSpecialSlots"]
    ncode = cd["nCodeSlots"]
    hoff = cd["hashOffset"]

    # 代码槽个数必须是 ceil(codeLimit / 页大小)
    if code_limit is not None and ps is not None and 0 < ps <= 30:
        pg = 1 << ps
        want_n = (code_limit + pg - 1) // pg
        if ncode == want_n:
            ck.ok("cd.ncodeslots", "%d == ceil(%d / %d)" % (ncode, code_limit, pg))
        else:
            ck.fail("cd.ncodeslots",
                    "%s != ceil(codeLimit %d / 2^%d %d) = %d"
                    % (hx(ncode), code_limit, ps, pg, want_n))
    else:
        ck.fail("cd.ncodeslots",
                "nCodeSlots=%s / codeLimit=%s / pageSize=%s 无法构成合法组合"
                % (hx(ncode), hx(code_limit), hx(ps)))

    # codeLimit 的覆盖范围
    if code_limit is None or code_limit > len(d):
        ck.fail("cd.codelimit",
                "%s 超过文件长度 %d" % (hx(code_limit), len(d)))
    else:
        others = [s for s in segs if s["name"] != "__LINKEDIT"]
        covered_end = max([s["fileoff"] + s["filesize"] for s in others] or [0])
        text = [s for s in segs if s["name"] == "__TEXT"]
        text_end = text[0]["fileoff"] + text[0]["filesize"] if text else None
        detail = "codeLimit=%d，__TEXT 末尾=%s，所有非 __LINKEDIT 段末尾=%d，dataoff=%d" % (
            code_limit, hx(text_end), covered_end, dataoff)
        if code_limit < covered_end or (text_end is not None and code_limit < text_end):
            ck.fail("cd.codelimit", "没有覆盖全部映射内容：" + detail)
        elif code_limit not in (dataoff, covered_end):
            ck.fail("cd.codelimit",
                    "既不是签名起点 dataoff 也不是段末尾：" + detail)
        else:
            ck.ok("cd.codelimit", detail)

    # 特殊槽不得压到头部字段上
    if hdr is None or hoff is None or hs is None:
        ck.fail("cd.hashoffset",
                "hashOffset=%s 无法与头部长度 %s（version 0x%x 未定义）/ "
                "hashSize %s 组合" % (hx(hoff), hx(hdr), version or 0, hx(hs)))
    else:
        special_base = hoff - (ns or 0) * hs
        if special_base < hdr:
            ck.fail("cd.hashoffset",
                    "hashOffset=%d，nSpecialSlots=%d × hashSize=%d → 特殊槽起点 %d "
                    "< 头部 %d（槽位压到头部字段上）"
                    % (hoff, ns or 0, hs, special_base, hdr))
        else:
            ck.ok("cd.hashoffset",
                  "hashOffset=%d，特殊槽 %d 个起点 %d >= 头部 %d"
                  % (hoff, ns or 0, special_base, hdr))

    # cd.length 自洽 + 在文件内
    if cd["length"] is None:
        ck.fail("cd.length", "读不出 length")
    else:
        cd_end = origin + cd["length"]
        if cd_end > len(d):
            ck.fail("cd.length",
                    "length=%d → 本体结束于 %d，越过文件尾 %d"
                    % (cd["length"], cd_end, len(d)))
        elif cd["length"] != (hoff or 0) + (ncode or 0) * (hs or 0):
            ck.fail("cd.length",
                    "length=%d != hashOffset(%s) + nCodeSlots(%s)*hashSize(%s) = %s"
                    % (cd["length"], hx(hoff), hx(ncode), hx(hs),
                       hx((hoff or 0) + (ncode or 0) * (hs or 0))))
        else:
            ck.ok("cd.length", "%d == hashOffset + nCodeSlots*hashSize"
                  % cd["length"])

    # CDHash 槽（槽 -1）
    hs_for_slot = want_hs or 32
    if not ns:
        ck.ok("cd.cdhash", "nSpecialSlots=0（ad-hoc 允许不存 CDHash 槽）")
    elif hoff is None:
        ck.fail("cd.cdhash", "hashOffset 读不出，无法定位槽 -1")
    else:
        slot_at = origin + hoff - hs_for_slot
        if hdr is not None and slot_at < origin + hdr:
            ck.fail("cd.cdhash",
                    "槽 -1 应在 origin+hashOffset-hashSize=%d，落在头部字段区"
                    "（origin+头部=%d），覆盖了 pageSize/hashType 等字段"
                    % (slot_at, origin + hdr))
        elif cd["length"] is not None and slot_at + hs_for_slot > origin + cd["length"]:
            ck.fail("cd.cdhash", "槽 -1 越出 CD blob")
        else:
            stored = d[slot_at:slot_at + hs_for_slot]
            blob = bytearray(d[origin:origin + cd["length"]])
            rel = slot_at - origin
            blob[rel:rel + hs_for_slot] = b'\0' * hs_for_slot
            calc = hashlib.sha256(bytes(blob)).digest()
            if stored == calc:
                ck.ok("cd.cdhash", "%d 字节，与重算的 %s 相符"
                      % (hs_for_slot, calc.hex()[:16]))
            else:
                ck.fail("cd.cdhash",
                        "槽内 %s != 重算（CD 自身清该槽后求 SHA-256）%s"
                        % (stored.hex()[:16], calc.hex()[:16]))

    # ── 每页摘要 ──
    check_pages(d, ck, cd, hs_for_slot, blob_end)

    # ── SuperBlob 里有没有「没人认领」的字节 ──
    avail = max(0, blob_end - dataoff)
    covered = bytearray(avail)
    hdr_len = 12 + 8 * (count or 0)
    for i in range(min(hdr_len, avail)):
        covered[i] = 1
    for etype, eoff in index:
        if eoff is None or eoff >= avail:
            continue
        blen = u32b(d, dataoff + eoff + 4) or 0
        for i in range(eoff, min(eoff + blen, avail)):
            covered[i] = 1
    stray = avail - sum(covered)
    if stray == 0:
        ck.ok("superblob.coverage", "blob 内 %d 字节都被头/index 覆盖" % avail)
    else:
        ck.fail("superblob.coverage",
                "blob 内 %d 字节既不在头/index 里也不属于任何被索引的 blob"
                "（lingc 在这里塞了 4 字节/页的 SlotMapping，Apple 没有这种 blob）"
                % stray)


def print_cd_fields(cd):
    print("INFO %-30s magic=%s length=%s version=%s flags=%s"
          % ("", hx(cd["magic"]), hx(cd["length"]), hx(cd["version"]),
             hx(cd["flags"])))
    print("INFO %-30s hashOffset=%s identOffset=%s nSpecialSlots=%s "
          "nCodeSlots=%s codeLimit=%s"
          % ("", hx(cd["hashOffset"]), hx(cd["identOffset"]),
             hx(cd["nSpecialSlots"]), hx(cd["nCodeSlots"]), hx(cd["codeLimit"])))
    print("INFO %-30s hashSize=%s hashType=%s platform=%s pageSize=%s spare2=%s"
          % ("", hx(cd["hashSize"]), hx(cd["hashType"]), hx(cd["platform"]),
             hx(cd["pageSize"]), hx(cd["spare2"])))
    print("INFO %-30s scatterOffset=%s teamOffset=%s spare3=%s"
          % ("", hx(cd["scatterOffset"]), hx(cd["teamOffset"]), hx(cd["spare3"])))


def check_pages(d, ck, cd, hs, blob_end):
    hoff = cd["hashOffset"]
    ncode = cd["nCodeSlots"]
    code_limit = cd["codeLimit"]
    if hoff is None or ncode is None or code_limit is None:
        ck.fail("pages.area", "hashOffset/nCodeSlots/codeLimit 读不出，无法重算")
        return
    first = cd["origin"] + hoff
    need = ncode * hs
    area_ok = first + need <= blob_end
    if area_ok:
        ck.ok("pages.area", "%d 个槽 × %d 字节 @%d" % (ncode, hs, first))
    else:
        ck.fail("pages.area",
                "页哈希区 [%d,%d) 越过 blob/文件末尾 %d（%d 个槽 × %d 字节；"
                "这些字节根本没落到文件里）"
                % (first, first + need, blob_end, ncode, hs))

    ps = cd["pageSize"]
    if ps is None or not (9 <= ps <= 16):
        ck.fail("pages.blocksize",
                "pageSize 不是 9..16 的 log2 页大小（见 cd.pagesize），"
                "分页口径无从确定")
        return
    pg = 1 << ps
    if not area_ok:
        return

    bad = 0
    shown = 0
    for i in range(ncode):
        start = i * pg
        stop = min(start + pg, code_limit)
        if stop < start:
            stop = start
        chunk = d[start:stop]
        if len(chunk) < pg:                       # 最后一页补 0 到整页
            chunk = chunk + b'\0' * (pg - len(chunk))
        calc = hashlib.sha256(chunk).digest()
        at = first + i * hs
        stored = d[at:at + hs]
        if stored != calc:
            bad += 1
            if shown < 4:
                ck.fail("pages.hash[%d]" % i,
                        "[%d,%d) 槽内 %s != 重算 %s"
                        % (start, stop, stored.hex()[:16], calc.hex()[:16]))
                shown += 1
    if bad == 0:
        ck.ok("pages.hash", "%d 页全部与文件字节重算相符" % ncode)
    elif bad > shown:
        ck.fail("pages.hash", "%d/%d 页不符（只列前 %d 页）" % (bad, ncode, shown))


def check_thread(d, ck, segs, thread):
    if thread is None:
        ck.fail("thread.exists", "没有 LC_UNIXTHREAD（MH_EXECUTE 必须给入口）")
        return
    if thread["flavor"] == ARM_THREAD_STATE64:
        ck.ok("thread.flavor", "6 (ARM_THREAD_STATE64)")
    else:
        ck.fail("thread.flavor", "%s（要 6 = ARM_THREAD_STATE64）"
                % hx(thread["flavor"]))
    if thread["count"] == ARM_THREAD_STATE64_COUNT:
        ck.ok("thread.count", "68 个 32 位字 = 272 字节")
    else:
        ck.fail("thread.count",
                "%d（要 %d = sizeof(arm_thread_state64_t) 272 / 4）"
                % (thread["count"] or 0, ARM_THREAD_STATE64_COUNT))
    if thread["cmdsize"] != 16 + ARM_THREAD_STATE64_SIZE:
        ck.fail("thread.cmdsize",
                "%d（要 8+8+272 = 288）" % thread["cmdsize"])
    else:
        ck.ok("thread.cmdsize", "288")

    base = thread["payload"]
    sp = u64l(d, base + 31 * 8)
    pc = u64l(d, base + 32 * 8)
    if pc:
        ck.ok("thread.pc", "pc=0x%x（下标 32）" % pc)
    else:
        ck.fail("thread.pc",
                "pc=0x0（下标 32 是空）；入口 0x%x 写在下标 31 = sp"
                % (sp or 0))
    if not pc:
        ck.fail("thread.entry", "pc 为 0，内核会从 0 开始取指")
        return
    hit = [s for s in segs
           if s["vmaddr"] is not None and s["vmsize"] is not None
           and s["vmaddr"] <= pc < s["vmaddr"] + s["vmsize"]]
    if not hit:
        ck.fail("thread.entry", "pc=0x%x 不在任何段内" % pc)
    elif not (hit[0]["initprot"] or 0) & VM_PROT_EXECUTE:
        ck.fail("thread.entry", "pc=0x%x 落在不可执行的段 %s 里"
                % (pc, hit[0]["name"]))
    else:
        ck.ok("thread.entry", "pc=0x%x 在 %s 的可执行范围内"
              % (pc, hit[0]["name"]))


# ── 入口 ──────────────────────────────────────────────────────────────────
def expand(args):
    files = []
    for a in args:
        if any(ch in a for ch in "*?["):
            hits = sorted(glob.glob(a))
            if not hits:
                print("WARN %-30s 无匹配文件" % a)
            files.extend(hits)
        elif os.path.isdir(a):
            files.extend(sorted(os.path.join(a, n) for n in os.listdir(a)
                                if os.path.isfile(os.path.join(a, n))))
        else:
            files.append(a)
    return files


def main(argv):
    files = expand(argv[1:])
    if not files:
        print("用法: macho_sign_check.py <文件|glob> [更多…]")
        return 2
    multi = len(files) > 1
    n_fail = n_ok = n_skip = 0
    for path in files:
        if multi:
            print("--- %s" % path)
        try:
            data = open(path, "rb").read()
        except OSError as exc:
            print("FAIL %-30s 读不出文件：%s" % ("open", exc))
            n_fail += 1
            continue
        ck = check_macho(data, path)
        if ck.fails:
            n_fail += 1
        elif ck.skipped:
            n_skip += 1
        else:
            n_ok += 1
        if multi:
            print("")
    if multi:
        print("== %d 个文件：%d 通过，%d 有 FAIL，%d 未签名跳过"
              % (len(files), n_ok, n_fail, n_skip))
    return 1 if n_fail else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
