/* ============================================================================
 * a64vm.c — 翎的 AArch64 产物解释器（C 版）
 *
 * 为什么需要它：lingc 只产 AArch64 机器码，而这台开发机是 x86-64。Python 版
 * 解释器（tools/a64run.py）已经能跑通全部已知答案语料，但速度只有 ~15 万条指令/秒，
 * 一个 fib(30) 要等两分钟 —— 当"能用的软件"不够。这个文件是同一套语义的 C 实现，
 * 目标是把速度提到千万条/秒量级，同时保持**行为与 Python 版逐字一致**（用同一批
 * .expect.txt 校准）。
 *
 * 设计取舍：
 *   · 只认 lingc 会生成的指令形状；遇到不认识的编码立刻报 pc/opcode 并退出，
 *     绝不猜 —— 覆盖率是显式的；
 *   · 内存用稀疏页哈希（map[页号] → 4096 字节页），几十万字节的 .bss 只占实际页；
 *   · 系统调用按 ABI 分派：linux/freebsd（svc #0 + x8）、darwin（svc #0x80 + x16，
 *     进位即出错）、wrenos（svc #imm 即调用号）、windows ARM64（PE 导入表跳板）。
 * ==========================================================================*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int64_t i64;

#define PAGE_BITS 12
#define PAGE_SIZE (1u << PAGE_BITS)
#define PAGE_MASK (PAGE_SIZE - 1)

/* ------------------------------------------------------------------ 内存 */
#define NPAGES 262144                   /* 1 GiB 上限，按页惰性分配 */
typedef struct { u64 key; u8 *mem; } PageEnt;
static PageEnt g_pages[NPAGES];
static int g_npages;

static u8 *page_find(u64 pno, int create) {
    u64 h = (pno * 0x9E3779B97F4A7C15ull) >> 20;
    int i = (int)(h & (NPAGES - 1));
    for (int probe = 0; probe < NPAGES; probe++) {
        PageEnt *e = &g_pages[i];
        if (e->mem && e->key == pno) return e->mem;
        if (!e->mem) {
            if (!create) return NULL;
            if (g_npages >= NPAGES - 1) { fprintf(stderr, "a64vm: 页表满\n"); exit(201); }
            e->mem = (u8 *)calloc(1, PAGE_SIZE);
            if (!e->mem) { fprintf(stderr, "a64vm: 内存不足\n"); exit(201); }
            e->key = pno; g_npages++;
            return e->mem;
        }
        i = (i + 1) & (NPAGES - 1);
    }
    return NULL;
}

static void mem_write(u64 addr, const u8 *src, u64 n) {
    while (n) {
        u64 pno = addr >> PAGE_BITS, off = addr & PAGE_MASK;
        u64 take = PAGE_SIZE - off; if (take > n) take = n;
        u8 *p = page_find(pno, 1);
        memcpy(p + off, src, (size_t)take);
        addr += take; src += take; n -= take;
    }
}
static void mem_read(u64 addr, u8 *dst, u64 n) {
    while (n) {
        u64 pno = addr >> PAGE_BITS, off = addr & PAGE_MASK;
        u64 take = PAGE_SIZE - off; if (take > n) take = n;
        u8 *p = page_find(pno, 0);
        if (p) memcpy(dst, p + off, (size_t)take);
        else memset(dst, 0, (size_t)take);
        addr += take; dst += take; n -= take;
    }
}
static u64 rd64(u64 a) { u64 v; mem_read(a, (u8 *)&v, 8); return v; }
static u32 rd32(u64 a) { u32 v; mem_read(a, (u8 *)&v, 4); return v; }
static void wr64(u64 a, u64 v) { mem_write(a, (u8 *)&v, 8); }

/* ------------------------------------------------------------------ 机器状态 */
enum { ABI_LINUX = 0, ABI_BSD = 1, ABI_DARWIN = 2, ABI_WRENOS = 3, ABI_WIN = 4 };

static u64 X[32];
static u64 SP, PC;
static int NZCV[4];              /* N Z C V */
static u64 g_insn;
static int g_abi = ABI_LINUX;
static int g_exit_code = -1;
static int g_trace;
static u64 g_stdin_pos;
static int g_have_stdin_bytes;
static const u8 *g_stdin; static u64 g_stdin_len;

/* PE 导入：IAT 槽被填成 0x7000_0000 + idx，遇到 br/blr 到该范围就调模拟函数 */
#define IMPORT_BASE 0x70000000ull
#define MAX_IMPORTS 64
static char g_imp_name[MAX_IMPORTS][64];
static int g_nimp;
static FILE *g_fds[32];
static int g_fd_used[32];

/* ------------------------------------------------------------------ 输出 */
/* 捕获模式：`ling test` 要把程序输出拿出来逐字比对，不能让它直接进控制台。
   （以前用 freopen("CON") 复位，在没有控制台的管道环境里会把 stdout 弄丢。） */
static u8 *g_cap;
static u64 g_caplen, g_capcap;
static int g_cap_on;

static void cap_begin(void) { g_cap_on = 1; g_caplen = 0; }
static void out_write(const u8 *p, u64 n) {
    if (!n) return;
    if (g_cap_on) {
        if (g_caplen + n > g_capcap) {
            u64 want = g_capcap ? g_capcap : 4096;
            while (want < g_caplen + n) want *= 2;
            g_cap = (u8 *)realloc(g_cap, (size_t)want);
            g_capcap = want;
        }
        memcpy(g_cap + g_caplen, p, (size_t)n);
        g_caplen += n;
        return;
    }
    fwrite(p, 1, (size_t)n, stdout);
}

/* ------------------------------------------------------------------ 工具 */
static i64 sext(u64 v, int bits) {
    u64 m = 1ull << (bits - 1);
    v &= (bits == 64) ? ~0ull : ((1ull << bits) - 1);
    return (i64)((v ^ m) - m);
}
static void set_nz(u64 r, int sf) {
    if (sf) { NZCV[0] = (r >> 63) & 1; NZCV[1] = (r == 0); }
    else { u32 r32 = (u32)r; NZCV[0] = (r32 >> 31) & 1; NZCV[1] = (r32 == 0); }
}
static int cond_ok(int c) {
    int n = NZCV[0], z = NZCV[1], cy = NZCV[2], v = NZCV[3];
    switch (c & 0xF) {
        case 0: return z;  case 1: return !z;
        case 2: return cy; case 3: return !cy;
        case 4: return n;  case 5: return !n;
        case 6: return v;  case 7: return !v;
        case 8: return cy && !z;   case 9: return !cy || z;
        case 10: return n == v;    case 11: return n != v;
        case 12: return !z && (n == v); case 13: return z || (n != v);
        default: return 1;
    }
}
static u64 shl32(u64 v, int sf) { return sf ? v : (v & 0xFFFFFFFFull); }

/* ------------------------------------------------------------------ 系统调用 */
static void do_exit(int code) { g_exit_code = code & 0xFF; }

static u64 peek_cstr(u64 addr, char *buf, int cap) {
    int i = 0;
    while (i < cap - 1) {
        u8 b; mem_read(addr + (u64)i, &b, 1);
        if (!b) break;
        buf[i++] = (char)b;
    }
    buf[i] = 0;
    return (u64)i;
}

static int sys_linux(u64 nr, u64 a0, u64 a1, u64 a2) {
    switch (nr) {
        case 64: { /* write */
            u8 *tmp = (u8 *)malloc(a2 ? a2 : 1);
            mem_read(a1, tmp, a2);
            if (a0 == 1 || a0 == 2) out_write(tmp, a2);
            else if (a0 < 32 && g_fd_used[a0]) { fwrite(tmp, 1, a2, g_fds[a0]); fflush(g_fds[a0]); }
            free(tmp);
            X[0] = a2; return 1;
        }
        case 63: { /* read */
            u64 n = a2;
            u8 *tmp = (u8 *)malloc(n ? n : 1);
            u64 got = 0;
            if (a0 < 32 && g_fd_used[a0]) {
                got = (u64)fread(tmp, 1, n, g_fds[a0]);
            } else if (g_have_stdin_bytes) {
                got = (g_stdin_len - g_stdin_pos); if (got > n) got = n;
                memcpy(tmp, g_stdin + g_stdin_pos, got); g_stdin_pos += got;
            } else {
                size_t r = fread(tmp, 1, n, stdin);
                got = (u64)r;
            }
            mem_write(a1, tmp, got);
            free(tmp);
            X[0] = got; return 1;
        }
        case 56: { /* openat */
            char path[1024]; peek_cstr(a1, path, sizeof path);
            const char *mode = (a2 & 0x41) ? "wb" : "rb";
            int fd = -1;
            for (int i = 3; i < 32; i++) if (!g_fd_used[i]) { fd = i; break; }
            if (fd < 0) { X[0] = (u64)-1; return 1; }
            g_fds[fd] = fopen(path, mode);
            if (!g_fds[fd]) { X[0] = (u64)-2; return 1; }
            g_fd_used[fd] = 1; X[0] = (u64)fd; return 1;
        }
        case 57: { /* close */
            if (a0 < 32 && g_fd_used[a0]) { fclose(g_fds[a0]); g_fd_used[a0] = 0; }
            X[0] = 0; return 1;
        }
        case 93: case 94: do_exit((int)a0); return 1;   /* exit / exit_group */
        case 172: X[0] = 1234; return 1;                /* getpid */
        case 113: {                                     /* clock_gettime */
            static u64 fake_ms = 1000;
            wr64(a1, fake_ms / 1000);
            wr64(a1 + 8, (fake_ms % 1000) * 1000000ull);
            X[0] = 0; return 1;
        }
        case 35: {                                      /* nanosleep：推进虚拟时钟 */
            static u64 fake_ms = 1000;
            (void)fake_ms;
            X[0] = 0; return 1;
        }
        default: break;
    }
    fprintf(stderr, "a64vm: 不支持的系统调用 %llu（linux）\n", (unsigned long long)nr);
    exit(201);
}

static int sys_bsd(u64 nr, u64 a0, u64 a1, u64 a2) {
    switch (nr) {
        case 1: do_exit((int)a0); return 1;
        case 3: return sys_linux(63, a0, a1, a2);
        case 4: return sys_linux(64, a0, a1, a2);
        case 6: return sys_linux(57, a0, a1, a2);
        case 20: X[0] = 1234; return 1;                 /* getpid */
        default: break;
    }
    fprintf(stderr, "a64vm: 不支持的系统调用 %llu（freebsd）\n", (unsigned long long)nr);
    exit(201);
}

static int sys_darwin(u64 nr, u64 a0, u64 a1, u64 a2) {
    /* darwin：号在 x16，svc #0x80，出错时进位=1 且 x0 是正 errno */
    switch (nr) {
        case 1: do_exit((int)a0); return 1;             /* exit */
        case 3: return sys_linux(63, a0, a1, a2);       /* read */
        case 4: return sys_linux(64, a0, a1, a2);       /* write */
        case 6: return sys_linux(57, a0, a1, a2);       /* close */
        case 20: X[0] = 1234; return 1;                 /* getpid */
        case 5: {                                       /* open */
            return sys_linux(56, (u64)-100, a0, a1);
        }
        case 116: {                                     /* gettimeofday */
            wr64(a0, 1000); wr64(a0 + 8, 0);
            X[0] = 0; return 1;
        }
        default: break;
    }
    fprintf(stderr, "a64vm: 不支持的系统调用 %llu（darwin）\n", (unsigned long long)nr);
    exit(201);
}

static int sys_wrenos(u64 nr, u64 a0, u64 a1, u64 a2) {
    switch (nr) {
        case 0: {                     /* SYS_WRITE 吃 NUL 结尾 C 串，没有长度参数 */
            char buf[4096]; u64 n = peek_cstr(a0, buf, (int)sizeof buf);
            out_write((const u8 *)buf, n); X[0] = n; return 1;
        }
        case 1: X[0] = 0; return 1;                     /* yield */
        case 2: do_exit((int)a0); return 1;             /* exit */
        case 3: X[0] = 1234; return 1;                  /* getpid */
        case 4: return sys_linux(63, a0, a1, a2);       /* read */
        default: break;
    }
    fprintf(stderr, "a64vm: 不支持的系统调用 %llu（wrenos）\n", (unsigned long long)nr);
    exit(201);
}

/* Windows ARM64：走导入表跳板 —— 我们把 IAT 槽填成 IMPORT_BASE+idx，
   br/blr 到那里就按名字模拟 kernel32 的几个函数。 */
static int win_import_call(int idx) {
    const char *n = g_imp_name[idx];
    if (!strcmp(n, "GetStdHandle")) { X[0] = 1; return 1; }          /* 假句柄 */
    if (!strcmp(n, "WriteFile") || !strcmp(n, "WriteConsoleA")) {
        u64 buf = X[1], len = X[2];
        u8 *tmp = (u8 *)malloc(len ? len : 1);
        mem_read(buf, tmp, len); out_write(tmp, len); free(tmp);
        if (X[3]) wr64(X[3], len);
        X[0] = 1; return 1;
    }
    if (!strcmp(n, "ReadFile")) {
        u64 buf = X[1], len = X[2];
        u8 *tmp = (u8 *)malloc(len ? len : 1);
        u64 got = 0;
        if (g_have_stdin_bytes) {
            got = g_stdin_len - g_stdin_pos; if (got > len) got = len;
            memcpy(tmp, g_stdin + g_stdin_pos, got); g_stdin_pos += got;
        } else {
            got = (u64)fread(tmp, 1, len, stdin);
        }
        mem_write(buf, tmp, got); free(tmp);
        if (X[3]) wr64(X[3], got);
        X[0] = 1; return 1;
    }
    if (!strcmp(n, "ExitProcess") || !strcmp(n, "ExitThread")) { do_exit((int)X[0]); return 1; }
    if (!strcmp(n, "GetCurrentProcessId")) { X[0] = 1234; return 1; }
    if (!strcmp(n, "GetLastError")) { X[0] = 0; return 1; }
    fprintf(stderr, "a64vm: 未模拟的导入函数 %s\n", n);
    exit(201);
}

/* ------------------------------------------------------------------ 分支辅助 */
static void step(void) {
    u64 pc = PC;
    u32 insn = rd32(pc);
    PC = pc + 4;
    g_insn++;

    /* ---- 分支 ---- */
    if ((insn & 0xFC000000u) == 0x14000000u) { PC = pc + ((u64)sext(insn & 0x3FFFFFF, 26) << 2); return; }
    if ((insn & 0xFC000000u) == 0x94000000u) { X[30] = pc + 4; PC = pc + ((u64)sext(insn & 0x3FFFFFF, 26) << 2); return; }
    if ((insn & 0xFF000010u) == 0x54000000u) { if (cond_ok(insn & 0xF)) PC = pc + ((u64)sext((insn >> 5) & 0x7FFFF, 19) << 2); return; }
    if ((insn & 0x7E000000u) == 0x34000000u) {                    /* CBZ/CBNZ */
        int sf = (insn >> 31) & 1, notz = (insn >> 24) & 1;
        u64 v = X[insn & 0x1F];
        if (!sf) v &= 0xFFFFFFFFull;
        int hit = notz ? (v != 0) : (v == 0);
        if (hit) PC = pc + ((u64)sext((insn >> 5) & 0x7FFFF, 19) << 2);
        return;
    }
    if ((insn & 0xFFFFFC1Fu) == 0xD61F0000u) {                    /* BR */
        u64 tgt = X[(insn >> 5) & 0x1F];
        if (tgt >= IMPORT_BASE && tgt < IMPORT_BASE + 0x1000) {
            /* 跳板是 movabs/ldr/br 三条，br 之后没有指令；导入函数"返回"要回 LR（调用者的 bl 打的） */
            win_import_call((int)(tgt - IMPORT_BASE));
            PC = X[30];
            return;
        }
        PC = tgt; return;
    }
    if ((insn & 0xFFFFFC1Fu) == 0xD63F0000u) {                    /* BLR */
        u64 tgt = X[(insn >> 5) & 0x1F];
        if (tgt >= IMPORT_BASE && tgt < IMPORT_BASE + 0x1000) {
            win_import_call((int)(tgt - IMPORT_BASE));
            return;
        }
        X[30] = pc + 4; PC = tgt; return;
    }
    if ((insn & 0xFFFFFC1Fu) == 0xD65F0000u) {                    /* RET */
        int r = (insn >> 5) & 0x1F;
        PC = (r == 30) ? X[30] : X[r];
        return;
    }
    if (insn == 0xD503201Fu) return;                               /* NOP */
    if ((insn & 0xFFE0001Fu) == 0xD4200000u) { do_exit(0x300); return; }  /* BRK */

    /* ---- SVC ---- */
    if ((insn & 0xFF00001Fu) == 0xD4000001u) {
        u64 imm = (insn >> 5) & 0xFFFF;
        if (g_abi == ABI_DARWIN) sys_darwin(X[16], X[0], X[1], X[2]);
        else if (g_abi == ABI_WRENOS) sys_wrenos(imm, X[0], X[1], X[2]);
        else if (g_abi == ABI_BSD) sys_bsd(X[8], X[0], X[1], X[2]);
        else sys_linux(X[8], X[0], X[1], X[2]);
        return;
    }

    /* ---- MOVZ / MOVN / MOVK ---- */
    {
        u32 base = insn & 0x7F800000u;
        if (base == 0x52800000u || base == 0x12800000u || base == 0x72800000u) {
            int rd = insn & 0x1F;
            int hw = (insn >> 21) & 3;
            u64 imm = (u64)((insn >> 5) & 0xFFFF) << (16 * hw);
            if (base == 0x52800000u) X[rd] = imm;
            else if (base == 0x12800000u) X[rd] = ~imm;
            else X[rd] = (X[rd] & ~(((u64)0xFFFF) << (16 * hw))) | imm;
            return;
        }
    }

    /* ---- 位域 UBFM/SBFM（LSL/LSR/ASR 立即数）---- */
    {
        u32 base = insn & 0x7F800000u;
        if (base == 0x53000000u || base == 0x13000000u) {
            int sf = (insn >> 31) & 1, w = sf ? 64 : 32;
            u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
            int immr = (insn >> 16) & 0x3F, imms = (insn >> 10) & 0x3F;
            int rn = (insn >> 5) & 0x1F, rd = insn & 0x1F;
            u64 src = (rn == 31 ? 0 : X[rn]) & mask;
            u64 rot = immr ? (((src >> immr) | (src << (w - immr))) & mask) : src;
            u64 val = rot & ((imms + 1 >= 64) ? ~0ull : ((1ull << (imms + 1)) - 1));
            if (base == 0x13000000u && ((val >> imms) & 1)) {
                val -= (1ull << (imms + 1));
                val &= mask;
            }
            if (rd != 31) X[rd] = val;
            return;
        }
    }

    /* ---- 逻辑（寄存器，移位）---- */
    if ((insn & 0x1F000000u) == 0x0A000000u) {
        int sf = (insn >> 31) & 1;
        int opc = (insn >> 29) & 3;
        int nbit = (insn >> 21) & 1;
        int rn = (insn >> 5) & 0x1F, rm = (insn >> 16) & 0x1F, rd = insn & 0x1F;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        u64 a = X[rn] & mask, b = X[rm] & mask;
        int sh = (insn >> 22) & 3, amt = (insn >> 10) & 0x3F;
        if (amt) {
            if (sh == 0) b = (b << amt) & mask;
            else if (sh == 1) b = (b >> amt) & mask;
            else if (sh == 2) b = (u64)(sext(b, sf ? 64 : 32) >> amt) & mask;
            else b = ((b >> amt) | (b << (sf ? 64 - amt : 32 - amt))) & mask;
        }
        if (nbit) b = (~b) & mask;
        u64 r;
        if (opc == 0) r = a & b;
        else if (opc == 1) r = a | b;
        else if (opc == 2) r = a ^ b;
        else r = a & b;
        if (rd != 31) X[rd] = r & mask;
        if (opc == 3) set_nz(r & mask, sf);
        return;
    }

    /* ---- 加/减（寄存器）---- */
    if ((insn & 0x1F200000u) == 0x0B000000u) {
        int sf = (insn >> 31) & 1, sub = (insn >> 30) & 1, sfl = (insn >> 29) & 1;
        int rn = (insn >> 5) & 0x1F, rm = (insn >> 16) & 0x1F, rd = insn & 0x1F;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        u64 a = X[rn] & mask, b = X[rm] & mask;
        int sh = (insn >> 22) & 3, amt = (insn >> 10) & 0x3F;
        if (amt) {
            if (sh == 0) b = (b << amt) & mask;
            else if (sh == 1) b = (b >> amt) & mask;
            else if (sh == 2) b = (u64)(sext(b, sf ? 64 : 32) >> amt) & mask;
            else b = ((b >> amt) | (b << (sf ? 64 - amt : 32 - amt))) & mask;
        }
        u64 r = sub ? (a - b) : (a + b);
        r &= mask;
        if (rd != 31) X[rd] = r;
        if (sfl) {
            int w = sf ? 64 : 32;
            int n = (int)((r >> (w - 1)) & 1);
            int z = (r == 0);
            int cy = sub ? (a >= b) : (r < a);
            int v = sub ? (((a ^ b) & (a ^ r)) >> (w - 1)) & 1 : ((~(a ^ b) & (a ^ r)) >> (w - 1)) & 1;
            NZCV[0] = n; NZCV[1] = z; NZCV[2] = cy; NZCV[3] = v;
        }
        return;
    }

    /* ---- 加/减（立即数）---- */
    if ((insn & 0x1F000000u) == 0x11000000u || (insn & 0x1F000000u) == 0x51000000u) {
        int sf = (insn >> 31) & 1, sub = (insn >> 30) & 1, sfl = (insn >> 29) & 1;
        int rn = (insn >> 5) & 0x1F, rd = insn & 0x1F;
        u64 imm = (insn >> 10) & 0xFFF;
        if ((insn >> 22) & 3) imm <<= 12;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        u64 a = (rn == 31 ? SP : X[rn]) & mask;
        u64 r = ((sub ? (a - imm) : (a + imm))) & mask;
        /* Rd=31 只在 S=0 时表示 SP；S=1（cmp）时是 XZR */
        if (sfl) {
            int w = sf ? 64 : 32;
            NZCV[0] = (int)((r >> (w - 1)) & 1);
            NZCV[1] = (r == 0);
            NZCV[2] = sub ? (a >= imm) : (r < a);
            NZCV[3] = sub ? (((a ^ imm) & (a ^ r)) >> (w - 1)) & 1 : ((~(a ^ imm) & (a ^ r)) >> (w - 1)) & 1;
        } else {
            if (rd == 31) SP = r; else X[rd] = r;
        }
        return;
    }

    /* ---- 乘加 / 乘减 ---- */
    if ((insn & 0x1F000000u) == 0x1B000000u) {
        int sf = (insn >> 31) & 1;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        int rn = (insn >> 5) & 0x1F, rm = (insn >> 16) & 0x1F, ra = (insn >> 10) & 0x1F, rd = insn & 0x1F;
        u64 a = X[rn] & mask, b = X[rm] & mask, c = X[ra] & mask;
        u64 r = ((insn >> 15) & 1) ? (c - a * b) : (c + a * b);
        if (rd != 31) X[rd] = r & mask;
        return;
    }

    /* ---- 除法 ---- */
    if ((insn & 0x1FE0FC00u) == 0x1AC00C00u || (insn & 0x1FE0FC00u) == 0x1AC00800u) {
        int sf = (insn >> 31) & 1;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        int rn = (insn >> 5) & 0x1F, rm = (insn >> 16) & 0x1F, rd = insn & 0x1F;
        u64 a = X[rn] & mask, b = X[rm] & mask;
        u64 r;
        if ((insn & 0x1FE0FC00u) == 0x1AC00C00u) {
            i64 sa = (i64)sext(a, sf ? 64 : 32), sb = (i64)sext(b, sf ? 64 : 32);
            r = (sb == 0) ? 0 : (u64)(sa / sb);
        } else {
            r = (b == 0) ? 0 : (a / b);
        }
        if (rd != 31) X[rd] = r & mask;
        return;
    }

    /* ---- 变量移位 ---- */
    if ((insn & 0x1FE0FC00u) == 0x1AC02000u || (insn & 0x1FE0FC00u) == 0x1AC02400u ||
        (insn & 0x1FE0FC00u) == 0x1AC02800u) {
        int sf = (insn >> 31) & 1, w = sf ? 64 : 32;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        int rn = (insn >> 5) & 0x1F, rm = (insn >> 16) & 0x1F, rd = insn & 0x1F;
        u64 a = X[rn] & mask, b = X[rm] & (w - 1);
        u32 k = insn & 0x1FE0FC00u;
        u64 r;
        if (k == 0x1AC02000u) r = (a << b) & mask;
        else if (k == 0x1AC02400u) r = a >> b;
        else r = (u64)(sext(a, w) >> b) & mask;
        if (rd != 31) X[rd] = r;
        return;
    }

    /* ---- CSEL / CSINC ---- */
    if ((insn & 0x1FE00C00u) == 0x1A800000u || (insn & 0x1FE00C00u) == 0x1A800400u) {
        int sf = (insn >> 31) & 1;
        u64 mask = sf ? ~0ull : 0xFFFFFFFFull;
        int rn = (insn >> 5) & 0x1F, rm = (insn >> 16) & 0x1F, rd = insn & 0x1F;
        u64 a = X[rn] & mask, b = X[rm] & mask;
        int ok = cond_ok((insn >> 12) & 0xF);
        u64 r = ((insn & 0x1FE00C00u) == 0x1A800000u) ? (ok ? a : b) : (ok ? a : (b + 1));
        if (rd != 31) X[rd] = r & mask;
        return;
    }

    /* ---- 访存：无符号立即数 ---- */
    if ((insn & 0x3B000000u) == 0x39000000u) {
        int size = (insn >> 30) & 3, opc = (insn >> 22) & 3;
        int rn = (insn >> 5) & 0x1F, rt = insn & 0x1F;
        u64 base = (rn == 31 ? SP : X[rn]);
        u64 addr = base + (((insn >> 10) & 0xFFF) << size);
        u64 width = 1ull << size;
        if (opc == 0) { u8 tmp[8]; u64 v = (rt == 31 ? 0 : X[rt]); memcpy(tmp, &v, 8); mem_write(addr, tmp, width); }
        else {
            u8 tmp[8] = {0}; mem_read(addr, tmp, width);
            u64 v = 0; memcpy(&v, tmp, 8);
            if (rt != 31) X[rt] = v;
        }
        return;
    }

    /* ---- 访存：imm9 家族（未缩放 / post / pre）---- */
    if ((insn & 0x3B000000u) == 0x38000000u) {
        int size = (insn >> 30) & 3, opc = (insn >> 22) & 3, mode = (insn >> 10) & 3;
        int rn = (insn >> 5) & 0x1F, rt = insn & 0x1F;
        u64 base = (rn == 31 ? SP : X[rn]);
        i64 imm = sext((insn >> 12) & 0x1FF, 9);
        u64 addr = (mode == 1) ? base : (u64)((i64)base + imm);
        u64 width = 1ull << size;
        if (opc == 0) { u8 tmp[8]; u64 v = (rt == 31 ? 0 : X[rt]); memcpy(tmp, &v, 8); mem_write(addr, tmp, width); }
        else {
            u8 tmp[8] = {0}; mem_read(addr, tmp, width);
            u64 v = 0; memcpy(&v, tmp, 8);
            if (rt != 31) X[rt] = v;
        }
        if (mode == 1 || mode == 3) {
            u64 nb = (u64)((i64)base + imm);
            if (rn == 31) SP = nb; else X[rn] = nb;
        }
        return;
    }

    /* ---- 成对访存 stp/ldp ---- */
    {
        u32 hi = insn & 0xFFC00000u;
        int load = -1, mode = 0, esz = 8;
        switch (hi) {
            case 0xA9000000u: load = 0; mode = 0; esz = 8; break;
            case 0xA9800000u: load = 0; mode = 2; esz = 8; break;
            case 0xA8800000u: load = 0; mode = 1; esz = 8; break;
            case 0x29000000u: load = 0; mode = 0; esz = 4; break;
            case 0x29800000u: load = 0; mode = 2; esz = 4; break;
            case 0x28800000u: load = 0; mode = 1; esz = 4; break;
            case 0xA9400000u: load = 1; mode = 0; esz = 8; break;
            case 0xA9C00000u: load = 1; mode = 2; esz = 8; break;
            case 0xA8C00000u: load = 1; mode = 1; esz = 8; break;
            case 0x29400000u: load = 1; mode = 0; esz = 4; break;
            case 0x29C00000u: load = 1; mode = 2; esz = 4; break;
            case 0x28C00000u: load = 1; mode = 1; esz = 4; break;
            default: break;
        }
        if (load >= 0) {
            int rt = insn & 0x1F, rt2 = (insn >> 10) & 0x1F, rn = (insn >> 5) & 0x1F;
            i64 imm = sext((insn >> 15) & 0x7F, 7) * esz;
            u64 base = (rn == 31 ? SP : X[rn]);
            u64 addr = (mode == 1) ? base : (u64)((i64)base + imm);
            u8 tmp[16];
            memset(tmp, 0, sizeof tmp);
            if (load) {                                  /* LDP */
                mem_read(addr, tmp, (u64)esz * 2);
                u64 v1, v2; memcpy(&v1, tmp, 8); memcpy(&v2, tmp + 8, 8);
                if (esz == 4) { v1 &= 0xFFFFFFFFull; v2 &= 0xFFFFFFFFull; }
                if (rt != 31) X[rt] = v1;
                if (rt2 != 31) X[rt2] = v2;
            } else {                                     /* STP（以前漏了这一半） */
                u64 v1 = (rt == 31 ? 0 : X[rt]), v2 = (rt2 == 31 ? 0 : X[rt2]);
                memcpy(tmp, &v1, 8); memcpy(tmp + 8, &v2, 8);
                mem_write(addr, tmp, (u64)esz * 2);
            }
            if (mode == 1 || mode == 2) {
                u64 nb = (u64)((i64)base + imm);
                if (rn == 31) SP = nb; else X[rn] = nb;
            }
            return;
        }
    }

", insn & 0x3B000000u, insn & 0x1F000000u, insn & 0x1FE0FC00u, insn & 0x1F200000u);
    fprintf(stderr, "a64vm: 不认识的指令 0x%08x @ 0x%llx（已执行 %llu 条）\n",
            insn, (unsigned long long)pc, (unsigned long long)g_insn);
    exit(201);
}

/* ------------------------------------------------------------------ 加载器 */
static u64 l_endian64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }
static u16 l_endian16(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static u32 l_endian32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }

static u64 load_elf(const u8 *d, u64 len, int abi_hint) {
    if (len < 64 || memcmp(d, "\x7f""ELF", 4) || d[4] != 2) {
        fprintf(stderr, "a64vm: 不是 ELF64\n"); exit(201);
    }
    u16 machine = l_endian16(d + 18);
    if (machine != 183) { fprintf(stderr, "a64vm: e_machine=%u（要 183=AArch64）\n", machine); exit(201); }
    u64 entry = l_endian64(d + 24), phoff = l_endian64(d + 32);
    u16 phes = l_endian16(d + 54), phn = l_endian16(d + 56);
    for (int i = 0; i < phn; i++) {
        const u8 *ph = d + phoff + (u64)i * phes;
        u32 type = l_endian32(ph);
        if (type != 1) continue;
        u64 off = l_endian64(ph + 8), va = l_endian64(ph + 16);
        u64 fsz = l_endian64(ph + 32), msz = l_endian64(ph + 40);
        if (fsz) mem_write(va, d + off, fsz);
        if (msz > fsz) { u8 *zero = (u8 *)calloc(1, (size_t)(msz - fsz)); mem_write(va + fsz, zero, msz - fsz); free(zero); }
    }
    g_abi = abi_hint;
    return entry;
}

static u64 load_pe(const u8 *d, u64 len) {
    if (len < 0x40) { fprintf(stderr, "a64vm: 文件太小\n"); exit(201); }
    u32 lfanew = l_endian32(d + 0x3C);
    if (lfanew + 24 > len) { fprintf(stderr, "a64vm: PE 头越界\n"); exit(201); }
    const u8 *pe = d + lfanew;
    if (memcmp(pe, "PE\0\0", 4)) { fprintf(stderr, "a64vm: 不是 PE\n"); exit(201); }
    u16 machine = l_endian16(pe + 4);
    if (machine != 0xAA64) { fprintf(stderr, "a64vm: PE machine=0x%x（要 0xAA64）\n", machine); exit(201); }
    u16 nsec = l_endian16(pe + 6);
    u16 optsz = l_endian16(pe + 20);
    const u8 *opt = pe + 24;
    u64 image_base = l_endian64(opt + 24);
    u32 entry_rva = l_endian32(opt + 16);
    u32 nrva = l_endian32(opt + 108);
    u32 imp_rva = 0, imp_size = 0;
    if (nrva > 1) { imp_rva = l_endian32(opt + 112 + 8); imp_size = l_endian32(opt + 112 + 12); }
    const u8 *sec = opt + optsz;
    for (int i = 0; i < nsec; i++) {
        const u8 *s = sec + (u64)i * 40;
        u32 vsize = l_endian32(s + 8), va = l_endian32(s + 12);
        u32 rawsz = l_endian32(s + 16), rawptr = l_endian32(s + 20);
        u64 n = rawsz < vsize ? rawsz : vsize;
        if (n) mem_write(image_base + va, d + rawptr, n);
        if (vsize > rawsz) {
            u8 *zero = (u8 *)calloc(1, vsize - rawsz);
            mem_write(image_base + va + rawsz, zero, vsize - rawsz);
            free(zero);
        }
    }
    /* 导入表：把 IAT 槽写成 IMPORT_BASE+idx，并记下函数名 */
    if (imp_rva) {
        u64 desc = image_base + imp_rva;
        for (int k = 0; k < 8; k++) {
            u64 drec = desc + (u64)k * 20;
            u32 ilt = l_endian32((const u8 *)&(u32){0});
            u8 buf[20]; mem_read(drec, buf, 20);
            u32 oft = l_endian32(buf), name_rva = l_endian32(buf + 12), ft = l_endian32(buf + 16);
            (void)ilt;
            if (!name_rva && !ft) break;
            u64 ent = image_base + oft, iat = image_base + ft;
            for (int j = 0; j < 32; j++) {
                u64 hv = rd64(ent + (u64)j * 8);
                if (!hv) break;
                char nm[64];
                peek_cstr(image_base + (hv & 0x7FFFFFFF) + 2, nm, sizeof nm);
                if (g_nimp < MAX_IMPORTS) {
                    strncpy(g_imp_name[g_nimp], nm, 63);
                    wr64(iat + (u64)j * 8, IMPORT_BASE + (u64)g_nimp);
                    g_nimp++;
                }
            }
        }
    }
    g_abi = ABI_WIN;
    return image_base + entry_rva;
}

static u64 load_macho(const u8 *d, u64 len) {
    if (len < 32) { fprintf(stderr, "a64vm: 文件太小\n"); exit(201); }
    u32 magic = l_endian32(d);
    if (magic != 0xFEEDFACFu) { fprintf(stderr, "a64vm: 不是 Mach-O 64（magic=0x%08x）\n", magic); exit(201); }
    u32 ncmds = l_endian32(d + 16);
    u64 off = 32, entry = 0;
    for (u32 i = 0; i < ncmds; i++) {
        u32 cmd = l_endian32(d + off), cmdsize = l_endian32(d + off + 4);
        if (cmd == 0x19) {                       /* LC_SEGMENT_64 */
            u64 vmaddr = l_endian64(d + off + 24);
            u64 fileoff = l_endian64(d + off + 40);
            u64 filesize = l_endian64(d + off + 48);
            if (filesize && fileoff + filesize <= len)
                mem_write(vmaddr, d + fileoff, filesize);
        } else if (cmd == 0x5) {                 /* LC_UNIXTHREAD：pc 在下标 32 */
            entry = l_endian64(d + off + 16 + 32 * 8);
        }
        if (!cmdsize) break;
        off += cmdsize;
    }
    if (!entry) { fprintf(stderr, "a64vm: Mach-O 里没找到入口（LC_UNIXTHREAD）\n"); exit(201); }
    g_abi = ABI_DARWIN;
    return entry;
}
/* ------------------------------------------------------------------ 入口 */
static u8 *read_all(const char *path, u64 *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "a64vm: 打不开 %s\n", path); exit(201); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *buf = (u8 *)malloc((size_t)n ? (size_t)n : 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); fprintf(stderr, "a64vm: 读不全\n"); exit(201); }
    fclose(f); *len = (u64)n; return buf;
}

int a64vm_run(const char *path, int argc, char **argv, const u8 *stdin_bytes, u64 stdin_len,
              int abi_hint, u64 max_insn, int trace);

/* 每次 run 前把全局状态清干净：REPL 会连续 run 很多次，若不清，
   第二次开始 g_exit_code 还是上次的 0，while(g_exit_code<0) 立刻退出 ——
   表现就是"REPL 里除了第一条，后面几条什么都不做"。 */
static void vm_reset(void) {
    for (int i = 0; i < 32; i++) X[i] = 0;
    SP = PC = 0;
    NZCV[0] = NZCV[1] = NZCV[2] = NZCV[3] = 0;
    g_exit_code = -1;
    g_insn = 0;
    g_nimp = 0;
    g_stdin_pos = 0;
    for (int i = 0; i < 32; i++) { if (g_fd_used[i]) { fclose(g_fds[i]); g_fd_used[i] = 0; } }
    for (int i = 0; i < NPAGES; i++) { if (g_pages[i].mem) { free(g_pages[i].mem); g_pages[i].mem = NULL; g_pages[i].key = 0; } }
    g_npages = 0;
}

int a64vm_run(const char *path, int argc, char **argv, const u8 *stdin_bytes, u64 stdin_len,
              int abi_hint, u64 max_insn, int trace) {
    vm_reset();
    u64 len = 0; u8 *d = read_all(path, &len);
    u64 entry;
    if (len > 2 && d[0] == 'M' && d[1] == 'Z') entry = load_pe(d, len);
    else if (len > 4 && d[3] == 0xFE && d[2] == 0xED && d[1] == 0xFA && d[0] == 0xCF) entry = load_macho(d, len);
    else entry = load_elf(d, len, abi_hint);

    g_trace = trace;
    g_have_stdin_bytes = (stdin_bytes != NULL);
    g_stdin = stdin_bytes; g_stdin_len = stdin_len; g_stdin_pos = 0;

    /* 栈：按 Linux 进程启动约定铺 [argc][argv0..][NULL][envp NULL] */
    u64 stk_top = 0x7FFF0000ull;
    SP = stk_top - 0x2000;
    u64 base = SP;
    wr64(base, (u64)argc);
    u64 sp = base + 0x1000;
    for (int i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]);
        mem_write(sp, (const u8 *)argv[i], n + 1);
        wr64(base + 8 * (u64)(i + 1), sp);
        sp += (u64)n + 1;
        if (sp & 7) sp = (sp + 7) & ~7ull;
    }
    wr64(base + 8 * (u64)(argc + 1), 0);
    wr64(base + 8 * (u64)(argc + 2), 0);
    X[0] = (u64)argc;
    X[1] = base + 8;
    PC = entry;

    u64 n = 0;
    while (g_exit_code < 0) {
        if (max_insn && n >= max_insn) {
            fprintf(stderr, "a64vm: 指令数超过上限 %llu（pc=0x%llx）\n",
                    (unsigned long long)max_insn, (unsigned long long)PC);
            return 201;
        }
        if (g_trace) fprintf(stderr, "0x%llx insn=0x%08x x0=%llx x8=%llu x16=%llu\n", (unsigned long long)PC, rd32(PC), (unsigned long long)X[0], (unsigned long long)X[8], (unsigned long long)X[16]);
        step();
        n++;
    }
    fflush(stdout);
    free(d);
    return g_exit_code;
}

#ifndef A64VM_NO_MAIN
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "用法: a64vm 产物 [参数...]\n"); return 2; }
    int abi = ABI_LINUX;
    const char *p = getenv("A64VM_ABI");
    if (p && !strcmp(p, "darwin")) abi = ABI_DARWIN;
    else if (p && !strcmp(p, "bsd")) abi = ABI_BSD;
    else if (p && !strcmp(p, "wrenos")) abi = ABI_WRENOS;
    int trace = getenv("A64VM_TRACE") != NULL;
    return a64vm_run(argv[1], argc - 1, argv + 1, NULL, 0, abi, 200000000ull, trace);
}
#endif
