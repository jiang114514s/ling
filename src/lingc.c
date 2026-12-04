/* ============================================================================
 * lingc.c — 翎 (Ling) 语言编译器
 *
 * 自研语言：自己的词法、语法、类型系统、AArch64 机器码生成器、ELF64 写出器。
 * 不依赖任何外部汇编器/链接器/C 运行时 —— 产出的二进制由本文件直接逐字节写出的
 * ELF 程序头描述，段内容是本编译器编码的 ARMv8-A 指令。
 *
 * 目标平台（同为 AArch64，但系统调用约定完全不同）：
 *   --target=wrenos : WrenOS（自研微内核，EL0 用户态，SVC #imm=syscall 号，
 *                     映像 <= 64 页，用户栈 4 KiB，SYS_WRITE 每次 <= 127 字节 C 串）
 *   --target=linux  : Linux/Android aarch64（svc #0 + x8=号，常规 ET_EXEC）
 *
 * 编译流程：lex -> parse -> sema/typecheck -> codegen -> ELF 布局 -> 写出
 * ==========================================================================*/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>

/* ---- 宿主移植层（Windows） -------------------------------------------------
 * 只服务一件事：把 lingc 当**交叉编译器**在 Windows/x86-64 宿主上跑。
 * 产物仍然是 AArch64 的 ELF / Mach-O / PE —— 与目标平台无关的部分一行没动。
 * 依赖宿主 POSIX 的三块按 LING_HOST_SELFEXEC 关掉：
 *   ① 进程内装载器 --exec（mmap + mprotect + 跳入口 + 内联汇编改 sp）
 *   ② --run（fork/exec/waitpid）
 *   ③ 产物可执行位（chmod 0755）
 * 换句话说：Windows 宿主能「编」，不能「当场跑产物」；要在本机跑，
 * 把产物拷到 AArch64 Linux/Android，或用 qemu-aarch64。 */
#if defined(_WIN32)
#  define LING_HOST_SELFEXEC 0
#  include <io.h>
#  include <direct.h>
#  include <process.h>
   /* CRT 的目录分隔符两种都收，但代码里按 '/' 拼路径、按 '/' 找目录，
      所以入口处把用户给的参数里的 '\\' 归一成 '/'（见 win_path_norm）。 */
static void win_path_norm(char *s) {
    if (!s) return;
    for (; *s; s++) if (*s == '\\') *s = '/';
}
#  define LING_STRTOK_R(s, d, sp) ling_strtok_r((s), (d), (sp))
#  include <wchar.h>
#  include <windows.h>
#  ifndef CP_UTF8
#    define CP_UTF8 65001
#  endif
#  ifndef CP_ACP
#    define CP_ACP 0          /* 系统 ANSI 代码页：中文系统上是 936(GBK) */
#  endif
   /* tcc 自带的 winapi 头只包了一小撮声明，这里自己补一条（kernel32 默认链上，
      符号本身有）。免得为一行调用去引 winbase/winnls。 */
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int, unsigned long,
                                                       const char *, int, wchar_t *, int);
__declspec(dllimport) int __stdcall WideCharToMultiByte(unsigned int, unsigned long,
                                                        const wchar_t *, int, char *, int,
                                                        const char *, int *);
__declspec(dllimport) int __stdcall SetConsoleOutputCP(unsigned int);
__declspec(dllimport) int __stdcall SetConsoleCP(unsigned int);
   /* 命令行参数进来的是本地代码页（中文系统 = GBK）字节，而编译器内部一律按
      UTF-8 处理路径（模块名、源文件名、产物名全是中文）。这里就地翻成 UTF-8。
      只做一次性转换、不复用、不释放 —— 与编译器整体的「一次性」策略一致。 */
static void win_argv_to_utf8(int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        wchar_t w[8192];
        if (MultiByteToWideChar(CP_ACP, 0, argv[i], -1, w, 8192) <= 0) continue;
        int m = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
        if (m <= 0) continue;
        { char *u = (char *)malloc((size_t)m + 1);
          if (!u) continue;
          if (WideCharToMultiByte(CP_UTF8, 0, w, -1, u, m, NULL, NULL) <= 0) { free(u); continue; }
          argv[i] = u; }
    }
}
   /* 控制台默认按本地代码页解释输出字节；改成 UTF-8，中文诊断才不是乱码。 */
static void win_console_utf8(void) { SetConsoleOutputCP(65001); SetConsoleCP(65001); }
   /* Windows 的 fopen() 按 ANSI 代码页解释文件名，而翎的源码/模块名/产物名
      到处都是 UTF-8 中文（rt/common/手机.ling、上手/01-你好.ling）。
      直接把 UTF-8 字节喂给 fopen 会「文件明明在，却说找不到」——
      所以这里统一转 UTF-16 再开。所有 fopen 调用点不用改。 */
static FILE *ling_fopen_utf8(const char *path, const char *mode) {
    wchar_t wp[4096], wm[16];
    if (!path || !mode) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 4096) <= 0) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, 16) <= 0) return NULL;
    return _wfopen(wp, wm);
}
#  define fopen(p, m) ling_fopen_utf8((p), (m))
   /* tcc/msvcrt 没有 strtok_r；自己实现，语义与 POSIX 一致（就地切分、可重入） */
static char *ling_strtok_r(char *s, const char *d, char **sp) {
    char *p = s ? s : (sp ? *sp : NULL);
    if (!p) return NULL;
    p += strspn(p, d);
    if (!*p) { if (sp) *sp = NULL; return NULL; }
    { char *q = p + strcspn(p, d);
      if (*q) { *q = 0; if (sp) *sp = q + 1; } else if (sp) *sp = NULL; }
    return p;
}
   /* msvcrt 只导出 _strtoui64；--base 要用 64 位无符号解析 */
#  define strtoull(s, e, b) ((unsigned long long)_strtoui64((s), (e), (b)))
   /* Windows 没有 POSIX 执行位；chmod 只用来给产物加可执行位，这里退化成空操作
      （NTFS 上没有等价的语义，产物拷到目标机时由目标机决定权限）。 */
static int ling_chmod_noop(const char *p, int mode) { (void)p; (void)mode; return 0; }
#  define chmod(p, m) ling_chmod_noop((p), (m))
#else
#  define LING_HOST_SELFEXEC 1
#  include <unistd.h>
#  include <sys/wait.h>
#  include <sys/mman.h>
#  define LING_STRTOK_R(s, d, sp) strtok_r((s), (d), (sp))
#endif

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t  i64;

static int g_silent;   /* 静默趟：跑完语义与生成流程但不落字节，用于引用分析 */
static int g_cur_fn = -1;  /* 静默趟里当前正在分析的函数下标（记调用边用） */
typedef struct { int from, to; } CEdge;
static CEdge g_edges[16384]; static int g_nedges;   /* 静默趟记录的调用边 */

/* ---------------------------------------------------------------- 通用工具 */

/* 模块源码登记表：报错要回显源码行，得先找到「当前文件」的那份源码。
   定义在模块装载那节；这里先声明，die() 直接查。 */
static const char *mod_src_for(const char *path);
static const char *g_diag_file = NULL;   /* 当前正在处理的模块文件，报错时带上 */

/* 回显源码行：把行号 n 对应的整行打到 stderr，并在 col（0 基）下面放 ^。
   只做「读得到就显示」的降级：拿不到源码时不额外输出，绝不影响原来的报错。 */
/* 从报错文本里认出「第几行、第几列」。
   消息有两种形状：编译器内部统一用 "翎:<行>: …"，解析器用 "<文件>:<行>: …"，
   两种都要能认出来，所以这里找「第一个 :纯数字: 的位置」。 */
static void diag_locate(const char *msg, int *line, int *col) {
    *line = 0; *col = -1;
    for (const char *p = msg; *p; p++) {
        if (*p != ':') continue;
        const char *q = p + 1;
        int v = 0;
        while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; }
        if (q == p + 1 || *q != ':') continue;      /* 不是 :数字: 形状 */
        *line = v;
        /* 引线解析器会在后面写「（第 N 列）」，有就指到列上 */
        const char *cp = strstr(q, "（第 ");
        if (cp) { int c = 0; if (sscanf(cp + strlen("（第 "), "%d", &c) == 1 && c > 0) *col = c - 1; }
        return;
    }
}
/* 没有列号时，退一步：把报错里引号括起来的那个名字在源码行里找出来，
   把 ^ 指到它下面 —— 对「未定义 'x'」「没有字段 'y'」这类最好用。 */
static int diag_col_from_msg(const char *line_src, size_t n, const char *msg) {
    const char *q1 = strchr(msg, '\'');
    if (!q1) return -1;
    const char *q2 = strchr(q1 + 1, '\'');
    if (!q2 || q2 == q1 + 1) return -1;
    size_t m = (size_t)(q2 - q1 - 1);
    if (m > n) return -1;
    for (size_t i = 0; i + m <= n; i++)
        if (!memcmp(line_src + i, q1 + 1, m)) {
            int bytes = (int)i;
            return bytes;
        }
    return -1;
}
static void diag_show_line(const char *src, int line, int col, const char *msg) {
    if (!src || line <= 0) return;
    const char *p = src;
    for (int i = 1; i < line && *p; i++) {
        p = strchr(p, '\n');
        if (!p) return;
        p++;
    }
    const char *e = strchr(p, '\n');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    while (n && (p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    if (col < 0 && msg) col = diag_col_from_msg(p, n, msg);
    int numw = 0; for (int v = line; v > 0; v /= 10) numw++;
    fprintf(stderr, "  %*d | %.*s\n", numw, line, (int)n, p);
    if (col >= 0 && (size_t)col <= n) {
        /* 制表符会撑宽显示，按 1 个空格对齐够用；中文列按字节数对齐也只差几格 */
        fprintf(stderr, "  %*s | %*s^\n", numw, "", col, "");
    }
}
static void die(const char *fmt, ...) __attribute__((noreturn));
static void die(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    /* 先把消息格式化到缓冲区：这样能从中认出「翎:<行>」并回显源码 */
    char msg[4096];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "lingc: error: ");
    /* 消息自己已经带了「文件:行:」的，就别再前缀一次（解析器用的就是这种形状）。
       判据是冒号之前出现了文件名里的字符，而不是光看「:数字:」—— 否则
       "翎:4: 未定义" 这种也会被误判成自带文件名，把前缀吃掉。 */
    int msg_has_file = 0;
    { const char *c1 = strchr(msg, ':');
      if (c1) {
          const char *q = c1 + 1;
          while (*q >= '0' && *q <= '9') q++;
          /* 冒号前那段看起来像路径/文件名（含 / 或 .ling 或就是源文件名）才算 */
          size_t plen = (size_t)(c1 - msg);
          msg_has_file = (q > c1 + 1 && *q == ':' && plen > 0 &&
                          (memchr(msg, '/', plen) != NULL ||
                           (plen >= 5 && !memcmp(c1 - 5, ".ling", 5)) ||
                           (g_diag_file && plen == strlen(g_diag_file) &&
                            !memcmp(msg, g_diag_file, plen))));
      } }
    if (g_diag_file && !msg_has_file) fprintf(stderr, "%s: ", g_diag_file);
    fprintf(stderr, "%s\n", msg);
    /* 消息里认得出「第几行」的，补上出错的源码行与 ^。
       两种消息形状都认："翎:<行>: …" 和 "<文件>:<行>: …"。 */
    { int ln = 0, col = -1;
      diag_locate(msg, &ln, &col);
      if (ln > 0) diag_show_line(mod_src_for(g_diag_file), ln, col, msg);
    }
    exit(1);
}
static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}
static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}
static char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* 动态字节缓冲 */
typedef struct { u8 *d; size_t len, cap; } Buf;
static void buf_need(Buf *b, size_t n) {
    if (b->len + n <= b->cap) return;
    size_t c = b->cap ? b->cap * 2 : 4096;
    while (c < b->len + n) c *= 2;
    b->d = realloc(b->d, c);
    if (!b->d) die("out of memory");
    memset(b->d + b->cap, 0, c - b->cap);
    b->cap = c;
}
static void buf_u8(Buf *b, u8 v)  { buf_need(b, 1); b->d[b->len++] = v; }
static void buf_u16(Buf *b, u16 v){ buf_need(b, 2); b->d[b->len++] = v; b->d[b->len++] = v >> 8; }
static void buf_u32(Buf *b, u32 v){ buf_need(b, 4);
    b->d[b->len++] = v; b->d[b->len++] = v >> 8; b->d[b->len++] = v >> 16; b->d[b->len++] = v >> 24; }
static void buf_u64(Buf *b, u64 v){ buf_need(b, 8);
    for (int i = 0; i < 8; i++) b->d[b->len++] = (u8)(v >> (8 * i)); }
static void buf_bytes(Buf *b, const void *p, size_t n) {
    buf_need(b, n); memcpy(b->d + b->len, p, n); b->len += n;
}

/* --------------------------------------------------------- 全局/编译选项 */

/* 两个正交维度：系统调用约定（ABI）与可执行文件容器（CONTAINER）。
   「适配一个操作系统」= 给一行目标表 + 一个 rt/<系统>/sys.ling 后端。 */
enum { ABIR_WREN = 0, ABIR_LINUX, ABIR_BSD, ABIR_DARWIN };
enum { CONT_ELF = 0, CONT_MACHO, CONT_PE };

typedef struct {
    const char *name;       /* --target=xxx */
    const char *abi_name;   /* 调用约定名，用于报错与文档 */
    const char *rt;         /* rt/<这里>/sys.ling */
    const char *os_label;   /* os_name() 的结果 */
    int abi, container;
    u64  base_va;           /* 装载基址 */
    size_t heap;            /* 语言堆默认大小 */
    int  pages_max;         /* 0 = 不限；WrenOS 是 64 */
    int  pack;              /* 段是否紧排（只喂自己写的装载器时才安全） */
    int  max_sysargs;       /* 该系统一次调用能带几个参数 */
    u64  exit_nr;           /* exit 的调用号 */
} Target;

static const Target g_targets[] = {
  /* name      abi_name  rt        os_label    abi          container   base          heap      pages pack args exit */
  { "wrenos",  "SVC imm16=syscall号", "wrenos",  "wrenos",  ABIR_WREN,   CONT_ELF,   0x400000ull,  16*1024,   64, 1, 3,   2 },
  { "linux",   "svc #0 + x8",         "linux",   "linux",   ABIR_LINUX,  CONT_ELF,   0x400000ull, 256*1024,    0, 0, 6,  94 },
  { "android", "svc #0 + x8",         "linux",   "android", ABIR_LINUX,  CONT_ELF,   0x400000ull, 256*1024,    0, 0, 6,  94 },
  { "freebsd", "svc #0 + x8",         "freebsd", "freebsd", ABIR_BSD,    CONT_ELF,   0x400000ull, 256*1024,    0, 0, 6,   1 },
  { "darwin",  "svc #0x80 + x16",     "darwin",  "darwin",  ABIR_DARWIN, CONT_MACHO, 0x100000000ull, 256*1024,  0, 0, 6,   1 },
  { "windows", "PE 导入表(kernel32)", "windows", "windows", ABIR_LINUX,  CONT_PE,    0x140000000ull, 256*1024,  0, 0, 6,   0 },
  { NULL, NULL, NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0 }
};
static const Target *TG = &g_targets[0];

#define MH_MAGIC_64   0xfeedfacfu
#define CPU_ARCH_ABI64 0x01000000u
#define CPU_TYPE_ARM64 (CPU_ARCH_ABI64 | 12u)
#define MH_EXECUTE     2u
#define MH_TWOLEVEL    0x80u
#define LC_SEGMENT_64  0x19u
#define LC_UNIXTHREAD  0x5u
#define LC_CODE_SIGNATURE 0x1Du
#define ARM_THREAD_STATE64 6u
#define VM_PROT_READ   1u
#define VM_PROT_WRITE  2u
#define VM_PROT_EXEC   4u
#define MACH_ALIGN     0x4000u                 /* arm64 上 16K 页 */

static int TGT_INDEX = 0;
#define TGT_WRENOS (TG->abi == ABIR_WREN)

static struct {
    int   target;   /* 仅作显示用；判定一律走 TG */
    u64   base_va;         /* 映像装载基址 */
    size_t heap_size;      /* .bss 里语言堆的大小 */
    int   bounds_check;    /* 下标越界检查 */
    int   nil_check;       /* 空指针解引用检查 */
    int   no_div_check;    /* 关掉除零检查（--no-div-check，换体积/速度） */
    int   allow_int_ptr;   /* 允许整数直接赋给指针 */
    int   dump_enc_flag;   /* --dump-enc：输出编码表供 binutils 对照 */
    int   verbose;
    int   print_deps, deps_only;
    const char *exec_file;   /* --exec：在进程内加载并运行这个 ELF */
    int   exec_argc;         /* --exec 之后传给程序的参数个数 */
    char *exec_argv[32];     /* 参数（含程序名） */
    int   dce;               /* 引用剔除（默认开） */
    const char *out;
    const char *srcfile;
    char  linghome[1024];
    char  imp[8][512];   /* -I 搜索路径 */
    int   nimp;
} O;


/* ------------------------------------------------------------------ 标签 */

#define NLABEL_MAX 32768
static u64 g_label_addr[NLABEL_MAX];
static char g_label_alive[NLABEL_MAX];
static const char *g_label_name[NLABEL_MAX];   /* 只为报错时用：label -> 是谁 */
static void lbl_name(int id, const char *n) { if (id >= 0 && id < NLABEL_MAX) g_label_name[id] = n; }
static int  g_nlabels;

static int label_new(void) {
    if (g_nlabels >= NLABEL_MAX) die("too many labels");
    int id = g_nlabels++;
    g_label_addr[id] = 0;
    g_label_alive[id] = 0;
    return id;
}
static void label_at(int id, u64 addr) { g_label_addr[id] = addr; g_label_alive[id] = 1; }

/* 需要打补丁的引用 */
enum { FX_B26, FX_BC19, FX_CBZ19, FX_MOVABS, FX_FRAME };
typedef struct { size_t pos; int label; int kind; i64 aux; } Fixup;
static Fixup *g_fix; static int g_nfix, g_capfix;
static void fix_add(size_t pos, int label, int kind) {
    if (g_silent) return;
    if (g_nfix == g_capfix) { g_capfix = g_capfix ? g_capfix * 2 : 256;
        g_fix = realloc(g_fix, sizeof(Fixup) * g_capfix); }
    g_fix[g_nfix].pos = pos; g_fix[g_nfix].label = label; g_fix[g_nfix].kind = kind;
    g_fix[g_nfix].aux = 0;
    g_nfix++;
}

/* ============================================================ 机器码编码器
 * 每条编码都经 tools/enc_check.py 与 GNU as 逐位对照过（见 tests/）。
 * 只有这里产出指令字，别处不手搓机器码。
 * ============================================================ */

static Buf TEXT;   /* 只读段的内容是若干 Item，不再用单一缓冲 */

static void w32(u32 v) { if (g_silent) return; buf_u32(&TEXT, v); }

/* 注意：枚举必须一路写全。少了 X13/X14/X15，后面的 X16 就变成 13、X17 变成 14 ——
   darwin 的调用号（要进 x16）和 PE 的导入跳板（要进 x17）会全部错位，
   产物在真机上必然跑不起来。这个坑直到用解释器真跑 darwin/windows 产物才暴露。 */
enum { X0=0,X1,X2,X3,X4,X5,X6,X7,X8,X9,X10,X11,X12,X13,X14,X15,X16,X17,X18,X19,X20,X21,
       X22,X23,X24,X25,X26,X27,X28,X29=29,X30=30,XSP=31,XZR=31 };

/* 条件码 */
enum { CC_EQ=0,CC_NE=1,CC_HS=2,CC_LO=3,CC_MI=4,CC_PL=5,CC_VS=6,CC_VC=7,
       CC_HI=8,CC_LS=9,CC_GE=10,CC_LT=11,CC_GT=12,CC_LE=13,CC_AL=14 };

static void i_add_r(int rd, int rn, int rm) { w32(0x8B000000u | (rm<<16) | (rn<<5) | rd); }
static void i_sub_r(int rd, int rn, int rm) { w32(0xCB000000u | (rm<<16) | (rn<<5) | rd); }
static void i_and_r(int rd, int rn, int rm) { w32(0x8A000000u | (rm<<16) | (rn<<5) | rd); }
static void i_orr_r(int rd, int rn, int rm) { w32(0xAA000000u | (rm<<16) | (rn<<5) | rd); }
static void i_eor_r(int rd, int rn, int rm) { w32(0xCA000000u | (rm<<16) | (rn<<5) | rd); }
static void i_mul  (int rd, int rn, int rm) { w32(0x9B007C00u | (rm<<16) | (rn<<5) | rd); }
static void i_sdiv (int rd, int rn, int rm) { w32(0x9AC00C00u | (rm<<16) | (rn<<5) | rd); }
static void i_udiv (int rd, int rn, int rm) { w32(0x9AC00800u | (rm<<16) | (rn<<5) | rd); }
static void i_msub (int rd, int rn, int rm, int ra){ w32(0x9B008000u | (rm<<16)|(ra<<10)|(rn<<5)|rd); }
static void i_neg  (int rd, int rn)         { w32(0xCB0003E0u | (rn<<16) | rd); }
static void i_mvn  (int rd, int rn)         { w32(0xAA2003E0u | (rn<<16) | rd); }
static void i_cmp_r(int rn, int rm)         { w32(0xEB00001Fu | (rm<<16) | (rn<<5)); }
static void i_cmp_i(int rn, u32 imm12)      { w32(0xF100001Fu | (imm12<<10) | (rn<<5)); }
/* ADD/SUB 的立即数字段只有 12 位：越界必须当场炸，绝不静默截断成别的数
   （曾经 by 10000 被截成小步长，一路跑飞成非法指令）。 */
static void i_add_i(int rd, int rn, u32 imm12) {
    if (imm12 > 0xFFFu) die("内部错误：add 立即数 %u 超出 12 位", imm12);
    w32(0x91000000u | (imm12<<10) | (rn<<5) | rd); }
static void i_sub_i(int rd, int rn, u32 imm12) {
    if (imm12 > 0xFFFu) die("内部错误：sub 立即数 %u 超出 12 位", imm12);
    w32(0xD1000000u | (imm12<<10) | (rn<<5) | rd); }
static void i_lsl  (int rd, int rn, int sh) {
    w32(0xD3400000u | (((64 - sh) & 63) << 16) | (rn << 5) | ((63 - sh) << 10) | rd); }
static void i_lsr  (int rd, int rn, int sh) {
    w32(0xD3400000u | (sh << 16) | (rn << 5) | (63 << 10) | rd); }
static void i_asr  (int rd, int rn, int sh) {
    w32(0x93400000u | (sh << 16) | (rn << 5) | (63 << 10) | rd); }
static void i_csel (int rd, int rn, int rm, int cc) {
    w32(0x9A800000u | (rm<<16) | (cc<<12) | (rn<<5) | rd); }
/* cset rd, <cc> 的真身是 csinc rd, xzr, xzr, <!cc>（bit10=1） */
static void i_cset (int rd, int cc) {
    w32(0x9A800400u | (31u<<16) | (((cc ^ 1) & 15) << 12) | (31u<<5) | rd); }
static void i_lslv(int rd, int rn, int rm) { w32(0x9AC02000u | (rm<<16) | (rn<<5) | rd); }
static void i_lsrv(int rd, int rn, int rm) { w32(0x9AC02400u | (rm<<16) | (rn<<5) | rd); }
static void i_asrv(int rd, int rn, int rm) { w32(0x9AC02800u | (rm<<16) | (rn<<5) | rd); }
static void i_movz (int rd, u32 imm16, int hw) {
    w32(0xD2800000u | ((u32)hw << 21) | (imm16 << 5) | rd); }
static void i_movk (int rd, u32 imm16, int hw) {
    w32(0xF2800000u | ((u32)hw << 21) | (imm16 << 5) | rd); }

/* 内存访问：unsigned offset（按访问宽度缩放）与 unscaled signed offset */
static void i_ldr  (int rt, int rn, u32 off)   { /* off：字节偏移，8 对齐 */
    w32(0xF9400000u | ((off>>3)<<10) | (rn<<5) | rt); }
static void i_str  (int rt, int rn, u32 off)   { w32(0xF9000000u | ((off>>3)<<10) | (rn<<5) | rt); }
static void i_ldrb (int rt, int rn, u32 off)   { w32(0x39400000u | (off<<10) | (rn<<5) | rt); }
static void i_strb (int rt, int rn, u32 off)   { w32(0x39000000u | (off<<10) | (rn<<5) | rt); }
static void i_ldurb (int rt, int rn, int simm9){ w32(0xF8400000u | (((u32)simm9 & 0x1FF)<<12) | (rn<<5) | rt); }
static void i_sturb (int rt, int rn, int simm9){ w32(0xF8000000u | (((u32)simm9 & 0x1FF)<<12) | (rn<<5) | rt); }

/* 成对访问：imm7 以 8 字节为单位 */
/* STP/LDP 前变址与后变址：bit22 是 L 位（0=store，1=load） */
static void i_stp_pre(int rt, int rt2, int rn, int imm7)
    { w32(0xA9800000u | ((u32)imm7 & 0x7F)<<15 | (rt2<<10) | (rn<<5) | rt); }
static void i_stp(int rt, int rt2, int rn, int imm7)
    { w32(0xA9000000u | ((u32)imm7 & 0x7F)<<15 | (rt2<<10) | (rn<<5) | rt); }
static void i_ldp_post(int rt, int rt2, int rn, int imm7)
    { w32(0xA8C00000u | ((u32)imm7 & 0x7F)<<15 | (rt2<<10) | (rn<<5) | rt); }
static void i_ldp(int rt, int rt2, int rn, int imm7)
    { w32(0xA9400000u | ((u32)imm7 & 0x7F)<<15 | (rt2<<10) | (rn<<5) | rt); }

/* 控制流 */
static size_t i_b(int label)  { size_t p = TEXT.len; w32(0x14000000u); fix_add(p, label, FX_B26); return p; }
static size_t i_bl(int label) { size_t p = TEXT.len; w32(0x94000000u); fix_add(p, label, FX_B26); return p; }
static size_t i_bcond(int cc, int label) {
    size_t p = TEXT.len; w32(0x54000000u | (u32)cc); fix_add(p, label, FX_BC19); return p; }
static size_t i_cbz(int rt, int label, int nonz) {
    size_t p = TEXT.len; w32((nonz ? 0xB5000000u : 0xB4000000u) | (rt<<5));
    fix_add(p, label, FX_CBZ19); return p; }
static size_t i_cbnz(int rt, int label) { return i_cbz(rt, label, 1); }
static void i_blr(int rn) { w32(0xD63F0000u | (rn<<5)); }
static void i_ret(void)   { w32(0xD65F03C0u); }
static void i_svc(u32 imm16){ w32(0xD4000001u | (imm16 << 5)); }
static void i_brk(u32 imm16){ w32(0xD4200000u | (imm16 << 5)); }

/* 64 位立即数：movz + 最多 3 个 movk（可回填） */
static void i_movabs(int rd, u64 v) {
    int n = (v <= 0xFFFFu) ? 1 : (v <= 0xFFFFFFFFu) ? 2 : (v <= 0xFFFFFFFFFFFFull) ? 3 : 4;
    i_movz(rd, (u32)(v & 0xFFFF), 0);
    for (int hw = 1; hw < n; hw++) i_movk(rd, (u32)((v >> (16 * hw)) & 0xFFFF), hw);
}
/* 变长：小常量只发一条，大常量最多四条 */
static size_t i_movabs_patchable(int rd, int label) {
    size_t p = TEXT.len;
    i_movz(rd, 0, 0); i_movk(rd, 0, 1); i_movk(rd, 0, 2); i_movk(rd, 0, 3);
    fix_add(p, label, FX_MOVABS);
    return p;
}
static void movabs_imm(int rd, u64 v) { /* 任意常量，无补丁需求 */ i_movabs(rd, v); }

/* 表达式栈槽位固定 16 字节：保证任何时刻 SP 都 16 对齐（ARMv8 对 SP 有对齐检查，
   半途 8 对齐会直接 SIGBUS）。 */
static void i_push(int rt)  { i_sub_i(XSP, XSP, 16); i_str(rt, XSP, 0); }
static void i_pop(int rt)   { i_ldr(rt, XSP, 0); i_add_i(XSP, XSP, 16); }

/* 载入一个可能很大的偏移处的字：目标 = base + off（off>4088 时分步） */
/* 读 base+off 的一个字。off 超出立即数范围时用 X9 兜（X9/X10 是全局 scratch，
 * 任何跨语句的活跃值都不允许放这两个寄存器）。 */
static void load_at(int rd, int base, i64 off) {
    if (off >= 0 && off <= 4088) { i_ldr(rd, base, (u32)off); return; }
    if (off >= -256 && off < 0)   { i_ldurb(rd, base, (int)off); return; }
    if (off > 0) { movabs_imm(X9, (u64)off); i_add_r(X9, base, X9); i_ldr(rd, X9, 0); return; }
    movabs_imm(X9, (u64)(-off)); i_sub_r(X9, base, X9); i_ldr(rd, X9, 0);
}
static void store_at(int rt, int base, i64 off) {
    if (off >= 0 && off <= 4088) { i_str(rt, base, (u32)off); return; }
    if (off >= -256 && off < 0)   { i_sturb(rt, base, (int)off); return; }
    if (off > 0) { movabs_imm(X9, (u64)off); i_add_r(X9, base, X9); i_str(rt, X9, 0); return; }
    movabs_imm(X9, (u64)(-off)); i_sub_r(X9, base, X9); i_str(rt, X9, 0);
}

/* --------------------------------------------------- 最终补丁（布局完成后） */
static void patch_all(u64 text_va) {
    for (int i = 0; i < g_nfix; i++) {
        Fixup *f = &g_fix[i];
        u32 *slot = (u32 *)(TEXT.d + f->pos);
        if (f->kind == FX_FRAME) { *slot |= ((u32)f->aux & 0xFFFu) << 10; continue; }
        u64 target = g_label_addr[f->label];
        if (!g_label_alive[f->label])
            die("引用了未生成字节的目标 '%s' (label %d, pos %zu) —— 引用分析漏标？",
                g_label_name[f->label] ? g_label_name[f->label] : "(未知)", f->label, f->pos);
        if (f->kind == FX_MOVABS) {
            u64 v = target;
            u32 rd = slot[0] & 31u;                 /* 四条指令同一个目标寄存器 */
            slot[0] = 0xD2800000u | ((u32)(v & 0xFFFF) << 5) | rd;
            slot[1] = 0xF2A00000u | ((u32)((v >> 16) & 0xFFFF) << 5) | rd;
            slot[2] = 0xF2C00000u | ((u32)((v >> 32) & 0xFFFF) << 5) | rd;
            slot[3] = 0xF2E00000u | ((u32)((v >> 48) & 0xFFFF) << 5) | rd;
            continue;
        }
        i64 delta = (i64)(target - (text_va + f->pos));
        if (f->kind == FX_B26) {
            if (delta < -0x8000000 || delta > 0x7FFFFFF)
            die("branch out of range (B26): delta=%lld pos=%zu label=%d",
                (long long)delta, f->pos, f->label);
            *slot |= ((u32)(delta >> 2) & 0x3FFFFFFu);
        } else if (f->kind == FX_BC19 || f->kind == FX_CBZ19) {
            if (delta < -0x400000 || delta > 0x3FFFFF)
            die("branch out of range (C19): delta=%lld pos=%zu label=%d",
                (long long)delta, f->pos, f->label);
            *slot |= ((u32)(delta >> 2) & 0x7FFFFu) << 5;
        }
    }
}
/* 只保留低 16 位为 0 的 movz 起始形式补丁（用于 rodata 地址：见 i_movabs_patchable） */

/* ==========================================================================
 * 2. 词法器
 * ==========================================================================*/

enum {
    TK_EOF, TK_IDENT, TK_NUM, TK_STR, TK_CHAR,
    TK_FN, TK_LET, TK_VAR, TK_IF, TK_ELIF, TK_ELSE, TK_WHILE, TK_FOR, TK_IN,
    TK_RETURN, TK_BREAK, TK_CONTINUE, TK_DEFER, TK_TYPE, TK_STRUCT, TK_IMPORT,
    TK_TRUE, TK_FALSE, TK_NULL, TK_AS, TK_BY,
    TK_LPAREN, TK_RPAREN, TK_LBRACK, TK_RBRACK, TK_LBRACE, TK_RBRACE,
    TK_COMMA, TK_COLON, TK_SEMI, TK_DOT, TK_DOTDOT, TK_ARROW, TK_HASH,
    TK_EQ, TK_EQEQ, TK_NEQ, TK_LT, TK_GT, TK_LE, TK_GE,
    TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PERCENT,
    TK_AMP, TK_BAR, TK_CARET, TK_TILDE, TK_SHL, TK_SHR, TK_BANG, TK_QUEST,
    TK_PLUSEQ, TK_MINUSEQ, TK_STAREQ, TK_SLASHEQ, TK_PERCENTEQ,
    TK_AMPEQ, TK_BAREQ, TK_CARETEQ, TK_SHLEQ, TK_SHREQ,
    TK_ANDAND, TK_OROR, TK_PLUSPLUS, TK_MINUSMINUS,
    /* ---- 行首标记语法（Lead Syntax，翎的正式代码形式）----
       @ 声明  $ 赋值/声明  \ 否则  > 引入  ^ 返回  = 函数  : 类型
       ? 条件  ~ 循环/跳出  * 遍历      # 注释
       这些字符在「行首」被识别为标记；行中仍按原运算符处理。 */
    TK_AT, TK_DOLLAR, TK_BACKSLASH,
    /* 缩进块（标记语法的块结构）：由词法器按缩进变化合成 */
    TK_INDENT, TK_DEDENT,
    /* 复合赋值内部用「op + '='」，这里给出基础 opcode 序号 */
    TK_OP_COUNT
};

typedef struct { int kind; const char *text; } Kw;
static const Kw keywords[] = {
    {TK_FN,"fn"}, {TK_LET,"let"}, {TK_VAR,"var"}, {TK_IF,"if"}, {TK_ELIF,"elif"},
    {TK_ELSE,"else"}, {TK_WHILE,"while"}, {TK_FOR,"for"}, {TK_IN,"in"},
    {TK_RETURN,"return"}, {TK_BREAK,"break"}, {TK_CONTINUE,"continue"},
    {TK_DEFER,"defer"}, {TK_TYPE,"type"}, {TK_STRUCT,"struct"},
    {TK_IMPORT,"import"}, {TK_TRUE,"true"}, {TK_FALSE,"false"}, {TK_NULL,"null"},
    {TK_AS,"as"}, {TK_ELIF,"elif"}, {TK_BY,"by"},
    {TK_ANDAND,"and"}, {TK_OROR,"or"}, {TK_BANG,"not"},
    /* ---- 中文关键字：翎的正式代码形式（ASCII 是兼容别名） ---- */
    {TK_FN,"函数"},   {TK_LET,"设"},     {TK_VAR,"可变"},
    {TK_IF,"如果"},   {TK_ELIF,"另若"},  {TK_ELSE,"否则"},
    {TK_WHILE,"当"},  {TK_FOR,"循"},     {TK_IN,"于"},   {TK_BY,"步"},
    {TK_RETURN,"返回"}, {TK_BREAK,"打断"}, {TK_CONTINUE,"继续"}, {TK_DEFER,"缓行"},
    {TK_TYPE,"类型"}, {TK_STRUCT,"结构"}, {TK_IMPORT,"引入"},
    {TK_TRUE,"真"},   {TK_FALSE,"假"},   {TK_NULL,"空"},
    {TK_ANDAND,"与"}, {TK_OROR,"或"},    {TK_BANG,"非"},
    {TK_DOT,"的"},                                   /* 成员访问：p 的 x */
    {-1, NULL}
};
typedef struct { const char *text; int kind; } Op;
/* 最长匹配优先：顺序即优先级 */
static const Op operators[] = {
    {"<<=",TK_SHLEQ}, {">>=",TK_SHREQ},
    {"==",TK_EQEQ}, {"!=",TK_NEQ}, {"<=",TK_LE}, {">=",TK_GE},
    {"&&",TK_ANDAND}, {"||",TK_OROR}, {"..",TK_DOTDOT}, {"->",TK_ARROW},
    {"++",TK_PLUSPLUS}, {"--",TK_MINUSMINUS},
    {"+=",TK_PLUSEQ}, {"-=",TK_MINUSEQ}, {"*=",TK_STAREQ}, {"/=",TK_SLASHEQ},
    {"%=",TK_PERCENTEQ}, {"&=",TK_AMPEQ}, {"|=",TK_BAREQ}, {"^=",TK_CARETEQ},
    {"<<",TK_SHL}, {">>",TK_SHR},
    {"+",TK_PLUS}, {"-",TK_MINUS}, {"*",TK_STAR}, {"/",TK_SLASH}, {"%",TK_PERCENT},
    {"&",TK_AMP}, {"|",TK_BAR}, {"^",TK_CARET}, {"~",TK_TILDE},
    {"(",TK_LPAREN}, {")",TK_RPAREN}, {"[",TK_LBRACK}, {"]",TK_RBRACK},
    {"{",TK_LBRACE}, {"}",TK_RBRACE}, {",",TK_COMMA}, {":",TK_COLON},
    {";",TK_SEMI}, {".",TK_DOT}, {"=",TK_EQ}, {"<",TK_LT}, {">",TK_GT},
    {"!",TK_BANG}, {"?",TK_QUEST},
    {"@",TK_AT}, {"$",TK_DOLLAR}, {"\\",TK_BACKSLASH},
    /* 中文标点形式（三字节，与 ASCII 标点等价；放在表尾不影响最长匹配） */
    {"\xe3\x80\x82",TK_SEMI},
    {"\xef\xbc\x9b",TK_SEMI},
    {"\xef\xbc\x8c",TK_COMMA},
    {"\xe3\x80\x81",TK_COMMA},
    {"\xef\xbc\x9a",TK_COLON},
    {"\xef\xbc\x88",TK_LPAREN},
    {"\xef\xbc\x89",TK_RPAREN},
    {"\xe3\x80\x90",TK_LBRACK},
    {"\xe3\x80\x91",TK_RBRACK},
    {"\xe2\x86\x92",TK_ARROW},
    {NULL,0}
};

typedef struct {
    int kind;
    int line;
    i64 num;            /* TK_NUM / TK_CHAR */
    char *text;         /* TK_IDENT 名字；TK_STR 解码后的字节 */
    int tlen;           /* TK_STR 字节长度 */
    int bol;            /* 是否为逻辑行首（该行第一个 token）*/
    int col;            /* 该 token 在本行的起始列（0 基，制表符按 1 计）*/
} Token;

typedef struct {
    const char *src; size_t pos, len;
    const char *path;
    int line;
    Token *tok; int ntok, captok;
    int bol;            /* 下一个 token 是否落在行首 */
    int col;            /* 下一个 token 的列号 */
} Lexer;

static void lex_add(Lexer *L, Token t) {
    if (L->ntok == L->captok) {
        L->captok = L->captok ? L->captok * 2 : 256;
        L->tok = realloc(L->tok, sizeof(Token) * L->captok);
        if (!L->tok) die("out of memory");
    }
    L->tok[L->ntok++] = t;
}
/* 标识符允许 UTF-8：>=0x80 的字节都算（UTF-8 的多字节序列每字节都在此范围，
   所以按字节判断既简单又不会误切）。中文写变量名/函数名是一等公民。 */
static int is_ident_start(int c) {
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||c>=0x80; }
static int is_digit(int c) { return c>='0'&&c<='9'; }
static int is_ident_char(int c) { return is_ident_start(c) || is_digit(c); }

/* 中文标点（形式的糖）不能当标识符的一部分：在这些序列处断开 */
static const char *cjk_puncts[] = {
    "\xe3\x80\x82", "\xef\xbc\x9b", "\xef\xbc\x8c", "\xe3\x80\x81",
    "\xef\xbc\x9a", "\xef\xbc\x88", "\xef\xbc\x89", "\xe3\x80\x90",
    "\xe3\x80\x91", "\xe2\x86\x92", "\xe3\x80\x8c", "\xe3\x80\x8d", NULL }; /* 。；，、：（）【】→「」 */
static int at_cjk_punct(Lexer *L, size_t pos) {
    for (int i = 0; cjk_puncts[i]; i++)
        if ((u8)L->src[pos] == (u8)cjk_puncts[i][0] &&
            pos + 2 < L->len &&
            (u8)L->src[pos+1] == (u8)cjk_puncts[i][1] &&
            (u8)L->src[pos+2] == (u8)cjk_puncts[i][2]) return 1;
    return 0;
}

static void lex_error(Lexer *L, const char *msg) {
    die("%s:%d: %s", L->path ? L->path : "?", L->line, msg);
}
static int peekc(Lexer *L, size_t off) {
    return L->pos + off < L->len ? (u8)L->src[L->pos + off] : -1;
}

/* 源码必须是合法 UTF-8。残缺的多字节序列（截断的汉字、半个 ※ / 「）如果放进来，
   会被当成标识符字节吃下去，然后从词法到语义一路带着乱码，报错消息本身也成了乱码。
   在入口一次性验完，报错精确到行和字节，下游就都能假定「文本是干净的」。 */
static void check_utf8(const char *src, size_t len, const char *path) {
    int line = 1;
    for (size_t i = 0; i < len; ) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n') { line++; i++; continue; }
        if (c < 0x80) { i++; continue; }
        int need = (c >= 0xC2 && c <= 0xDF) ? 1
                 : (c >= 0xE0 && c <= 0xEF) ? 2
                 : (c >= 0xF0 && c <= 0xF4) ? 3 : -1;
        int good = (need >= 0) && (i + (size_t)need < len);
        for (int k = 1; good && k <= need; k++)
            if (((unsigned char)src[i+k] & 0xC0) != 0x80) good = 0;
        if (!good)
            die("%s:%d: 源码不是合法 UTF-8：字节 0x%02x 处断了（多字节字符被截断？）",
                path, line, c);
        i += (size_t)need + 1;
    }
}

static void lex_run(Lexer *L) {
    /* UTF-8 BOM：Windows 记事本默认会写，不能让它粘在第一个关键字上
       （否则报「看到 '\ufeff引入'」这种莫名其妙的错）。 */
    if (L->len >= 3 && (u8)L->src[0]==0xEF && (u8)L->src[1]==0xBB && (u8)L->src[2]==0xBF)
        L->pos = 3;
    L->bol = 1;                      /* 文件开头即逻辑行首 */
    L->col = 0;
    for (;;) {
        /* 跳过空白与注释；行号在此维护 */
        for (;;) {
            while (L->pos < L->len && (L->src[L->pos]==' '||L->src[L->pos]=='\t'||
                   L->src[L->pos]=='\r'||L->src[L->pos]=='\n')) {
                if (L->src[L->pos]=='\n') { L->line++; L->bol = 1; L->col = 0; }
                else if (L->src[L->pos]=='\t') L->col++;
                else if (L->bol || L->col) L->col++;
                L->pos++;
            }
            if (L->pos < L->len && (u8)L->src[L->pos]==0xE2 &&
                L->pos+2 < L->len && (u8)L->src[L->pos+1]==0x80 && (u8)L->src[L->pos+2]==0xBB) {
                /* ※（U+203B）行注释：翎的形式记号，三字节 UTF-8 E2 80 BB */
                L->pos += 3;
                while (L->pos < L->len && L->src[L->pos] != '\n') L->pos++;
                continue;
            }
            if (L->pos < L->len && L->src[L->pos]=='#') {      /* 到行尾 */
                if (L->pos+1 < L->len && L->src[L->pos+1]=='!') { /* shebang 容错 */
                    L->pos += 2; continue;
                }
                while (L->pos < L->len && L->src[L->pos] != '\n') L->pos++;
                continue;
            }
            if (L->pos + 1 < L->len && L->src[L->pos]=='/' && L->src[L->pos+1]=='/') {
                while (L->pos < L->len && L->src[L->pos] != '\n') L->pos++;
                continue;
            }
            if (L->pos + 1 < L->len && L->src[L->pos]=='/' && L->src[L->pos+1]=='*') {
                L->pos += 2;
                while (L->pos + 1 < L->len && !(L->src[L->pos]=='*'&&L->src[L->pos+1]=='/')) {
                    if (L->src[L->pos]=='\n') L->line++;
                    L->pos++;
                }
                if (L->pos + 1 < L->len) L->pos += 2; else lex_error(L, "未闭合的块注释");
                continue;
            }
            break;
        }
        if (L->pos >= L->len) break;
        int c = (u8)L->src[L->pos];
        int start_line = L->line;
        /* 行首标记语法：逻辑行首个 token 处的若干字符有专义。
           `!` 是行首「调用」标记（行中仍是取反），必须排在运算符最长匹配之前，
           否则它会被通用匹配吃掉。其余标记（@ $ \ > ^ = : ? ~ *）在行中本来
           就是运算符，走通用路径即可，无需在这里特判。 */
        if (L->bol && c=='!') {
            Token bt; memset(&bt, 0, sizeof bt);
            bt.kind = TK_BANG; bt.line = start_line; bt.bol = 1; bt.col = L->col;
            L->pos++; L->bol = 0; L->col++;
            lex_add(L, bt);
            continue;
        }
        Token t; memset(&t, 0, sizeof t);
        t.line = start_line; t.bol = L->bol; t.col = L->col;
        L->bol = 0;
        if (is_ident_start(c) && !at_cjk_punct(L, L->pos)) {
            size_t s = L->pos;
            while (L->pos < L->len && is_ident_char((u8)L->src[L->pos]) &&
                   !at_cjk_punct(L, L->pos)) L->pos++;
            size_t n = L->pos - s;
            t.text = xstrndup(L->src + s, n);
            t.kind = TK_IDENT;
            for (const Kw *k = keywords; k->text; k++)
                if (!strcmp(k->text, t.text)) { t.kind = k->kind; break; }
            lex_add(L, t);
            continue;
        }
        if (is_digit(c)) {
            u64 v = 0; int base = 10;
            if (c=='0' && (peekc(L,1)=='x'||peekc(L,1)=='X')) { base=16; L->pos+=2; }
            else if (c=='0' && (peekc(L,1)=='b'||peekc(L,1)=='B')) { base=2; L->pos+=2; }
            else if (c=='0' && (peekc(L,1)=='o'||peekc(L,1)=='O')) { base=8; L->pos+=2; }
            int digits = 0;
            while (L->pos < L->len) {
                int d = (u8)L->src[L->pos];
                int val;
                if (d=='_') { L->pos++; continue; }
                if (d>='0'&&d<='9') val=d-'0';
                else if (d>='a'&&d<='f') val=d-'a'+10;
                else if (d>='A'&&d<='F') val=d-'A'+10;
                else break;
                if (val >= base) break;
                v = v * base + val; digits++; L->pos++;
            }
            if (!digits) lex_error(L, "非法数字字面量");
            t.kind = TK_NUM; t.num = (i64)v; lex_add(L, t);
            continue;
        }
        if (c=='"' || c=='\'' || ((u8)c==0xE3 && peekc(L,1)==0x80 && peekc(L,2)==0x8C)) {
            /* 「…」（U+300C/300D）：翎的字符串形式，与 "…" 等价 */
            int quote = c;
            if ((u8)c == 0xE3) { L->pos += 3; quote = 0x300C; } else { L->pos++; }
            Buf b = {0,0,0};
            int close1 = (quote == 0x300C) ? 0x8D : quote;   /* 」=U+300D 的第 3 字节 */
            while (L->pos < L->len) {
                if (quote == 0x300C) {
                    if ((u8)L->src[L->pos] == 0xE3 && L->pos+2 < L->len &&
                        (u8)L->src[L->pos+1] == 0x80 && (u8)L->src[L->pos+2] == close1) break;
                } else if ((u8)L->src[L->pos] == quote) break;
                if (L->src[L->pos]=='\n') lex_error(L, "字符串里有裸换行");
                if (L->src[L->pos] != '\\') { buf_u8(&b, (u8)L->src[L->pos]); L->pos++; continue; }
                L->pos++;
                if (L->pos >= L->len) lex_error(L, "转义序列不完整");
                int e = (u8)L->src[L->pos++];
                int map = e=='n'?'\n':e=='t'?'\t':e=='r'?'\r':e=='0'?0:e=='\\'?'\\':
                          e=='"'?'"':e=='\''?'\'':e=='{'?'{':e=='}'?'}':-1;
                if (map < 0) {
                    if (e=='x') { /* \xHH */
                        int v=0; for (int i=0;i<2 && L->pos<L->len;i++){int d=L->src[L->pos];
                            int dv=(d>='0'&&d<='9')?d-'0':(d>='a'&&d<='f')?d-'a'+10:(d>='A'&&d<='F')?d-'A'+10:-1;
                            if (dv<0) break; v=v*16+dv; L->pos++; }
                        buf_u8(&b,(u8)v);
                    } else { buf_u8(&b, (u8)e); }   /* 未知转义按字面保留 */
                    continue;
                }
                buf_u8(&b, (u8)map);
            }
            if (L->pos >= L->len) lex_error(L, "字符串未闭合");
            L->pos += (quote == 0x300C) ? 3 : 1;       /* 收尾引号（」占 3 字节） */
            if (quote == '\'') {
                if (b.len != 1) lex_error(L, "字符字面量必须是单个字符");
                t.kind = TK_NUM; t.num = b.d[0];
                free(b.d);
            } else {
                /* 空字符串 "" 也得有合法的缓冲区：否则下游 strcmp/memcmp 拿到 NULL 就崩
                   （fuzz 就是拿 import "" 把编译器敲死的）。
                   注意只给「空串」兜底：非空串的 tlen 必须还是纯字节数，
                   多塞一个字节会让所有字符串字面量整体错位（字节比对套件抓过一次）。 */
                if (!b.d) { buf_u8(&b, 0); b.len = 0; }
                t.kind = TK_STR; t.text = (char*)b.d; t.tlen = (int)b.len;
            }
            lex_add(L, t);
            continue;
        }
        /* 运算符：最长匹配 */
        {
            const Op *hit = NULL;
            for (const Op *o = operators; o->text; o++) {
                size_t n = strlen(o->text);
                if (L->pos + n <= L->len && !memcmp(L->src + L->pos, o->text, n)) {
                    hit = o; L->pos += n; break;
                }
            }
            if (!hit) {
                char m[64];
                snprintf(m, sizeof m, "无法识别的字符（字节 0x%02x）", (u8)L->src[L->pos]);
                lex_error(L, m);
            }
            t.kind = hit->kind; lex_add(L, t);
            continue;
        }
    }
    Token e; memset(&e, 0, sizeof e); e.kind = TK_EOF; e.line = L->line;
    lex_add(L, e);
}

/* ==========================================================================
 * 3. 类型系统
 * ==========================================================================*/

enum {
    TY_VOID, TY_INT, TY_BOOL, TY_BYTE, TY_STR, TY_PTR, TY_ARR, TY_SLICE,
    TY_STRUCT, TY_FN, TY_MODULE
};

typedef struct Type Type;

typedef struct StructDef {
    char *name;
    const char *mod;      /* 定义它的模块：UFCS 靠这个找归属函数 */
    int nfield;
    struct { char *name; Type *ty; int off; } f[64];
    int size;
} StructDef;

struct Type {
    int kind;
    const char *name;
    Type *elem;       /* PTR/ARR/SLICE 的元素类型 */
    int n;            /* 数组长度 */
    StructDef *sd;    /* STRUCT */
    /* FN */
    Type *ret; int npars; Type **pars;
};

static Type *g_types[4096]; static int g_ntypes;
static StructDef *g_structs[256]; static int g_nstructs;

static Type T_VOID, T_INT, T_BOOL, T_BYTE, T_STR, T_MODULE;

static void types_init(void) {
    T_VOID.kind=TY_VOID; T_VOID.name="void";
    T_INT.kind=TY_INT;   T_INT.name="int";
    T_BOOL.kind=TY_BOOL; T_BOOL.name="bool";
    T_BYTE.kind=TY_BYTE; T_BYTE.name="byte";
    T_STR.kind=TY_STR;   T_STR.name="str";
    T_MODULE.kind=TY_MODULE; T_MODULE.name="(模块名)";
    g_types[g_ntypes++] = &T_VOID; g_types[g_ntypes++] = &T_INT;
    g_types[g_ntypes++] = &T_BOOL; g_types[g_ntypes++] = &T_BYTE;
    g_types[g_ntypes++] = &T_STR;
}
static Type *type_new(int kind) {
    Type *t = xmalloc(sizeof(Type)); memset(t, 0, sizeof *t); t->kind = kind; return t;
}
static Type *type_ptr(Type *e) {
    for (int i=0;i<g_ntypes;i++) { Type *t=g_types[i];
        if (t->kind==TY_PTR && t->elem==e) return t; }
    Type *t=type_new(TY_PTR); t->elem=e; t->name="ptr";
    if (g_ntypes>=4096) die("too many types"); g_types[g_ntypes++]=t; return t;
}
static Type *type_arr(Type *e, int n) {
    for (int i=0;i<g_ntypes;i++) { Type *t=g_types[i];
        if (t->kind==TY_ARR && t->elem==e && t->n==n) return t; }
    Type *t=type_new(TY_ARR); t->elem=e; t->n=n; t->name="arr";
    if (g_ntypes>=4096) die("too many types"); g_types[g_ntypes++]=t; return t;
}
static Type *type_slice(Type *e) {
    for (int i=0;i<g_ntypes;i++) { Type *t=g_types[i];
        if (t->kind==TY_SLICE && t->elem==e) return t; }
    Type *t=type_new(TY_SLICE); t->elem=e; t->name="slice";
    if (g_ntypes>=4096) die("too many types"); g_types[g_ntypes++]=t; return t;
}
/* 类型别名表：type Id = int */
static struct { char *name; Type *ty; } g_alias[256];
static int g_nalias;
static void alias_add(const char *name, Type *t) {
    for (int i = 0; i < g_nalias; i++)
        if (!strcmp(g_alias[i].name, name)) { g_alias[i].ty = t; return; }
    if (g_nalias >= 256) die("too many type aliases");
    g_alias[g_nalias].name = xstrdup(name); g_alias[g_nalias].ty = t; g_nalias++;
}
static Type *alias_lookup(const char *name) {
    for (int i = 0; i < g_nalias; i++) if (!strcmp(g_alias[i].name, name)) return g_alias[i].ty;
    return NULL;
}
static StructDef *struct_lookup(const char *name) {
    for (int i=0;i<g_nstructs;i++) if (!strcmp(g_structs[i]->name,name)) return g_structs[i];
    return NULL;
}
static Type *type_struct(StructDef *sd) {
    for (int i=0;i<g_ntypes;i++) { Type *t=g_types[i];
        if (t->kind==TY_STRUCT && t->sd==sd) return t; }
    Type *t=type_new(TY_STRUCT); t->sd=sd; t->name=sd->name;
    if (g_ntypes>=4096) die("too many types"); g_types[g_ntypes++]=t; return t;
}
/* 内存占用：标量一律 8 字节槽位；byte 在数组/结构体里是 1 字节 */
static int type_size(Type *t);
/* 数组/结构体里 byte 与 bool 都只占 1 字节（访问统一走 ldrb/strb） */
static int elem_size(Type *t) { return (t->kind==TY_BYTE||t->kind==TY_BOOL) ? 1 : type_size(t); }
static int type_size(Type *t) {
    switch (t->kind) {
        case TY_VOID:  return 0;
        case TY_INT: case TY_BOOL: case TY_BYTE: case TY_STR:
        case TY_PTR:   case TY_FN:  case TY_SLICE: return 8;
        case TY_ARR:   return t->n * elem_size(t->elem);
        case TY_STRUCT: return t->sd->size;
    }
    return 8;
}
static const char *type_name(Type *t) {
    static char buf[96];
    switch (t->kind) {
        case TY_VOID: return "void";
        case TY_INT: return "int"; case TY_BOOL: return "bool";
        case TY_BYTE: return "byte"; case TY_STR: return "str";
        case TY_PTR: snprintf(buf,sizeof buf,"*%s", type_name(t->elem)); return buf;
        case TY_ARR: snprintf(buf,sizeof buf,"[%d]%s", t->n, type_name(t->elem)); return buf;
        case TY_SLICE: snprintf(buf,sizeof buf,"[]%s", type_name(t->elem)); return buf;
        case TY_STRUCT: return t->sd->name;
        case TY_FN: return "fnptr";
    }
    return "?";
}
static int type_eq(Type *a, Type *b) {
    if (a==b) return 1;
    if (!a||!b||a->kind!=b->kind) return 0;
    switch (a->kind) {
        case TY_PTR: case TY_SLICE: return type_eq(a->elem,b->elem);
        case TY_ARR: return a->n==b->n && type_eq(a->elem,b->elem);
        case TY_STRUCT: return a->sd==b->sd;
        case TY_FN: {
            if (a->npars!=b->npars || !type_eq(a->ret,b->ret)) return 0;
            for (int i=0;i<a->npars;i++) if (!type_eq(a->pars[i],b->pars[i])) return 0;
            return 1;
        }
    }
    return 0;
}
static struct Type *index_elem(struct Type *c);
static int type_is_intlike(Type *t)  { return t && (t->kind==TY_INT||t->kind==TY_BOOL||t->kind==TY_BYTE); }
/* UFCS：接收者类型的「家」模块。str -> "str"，结构体 -> 定义它的模块。 */
static const char *type_home(Type *t) {
    if (!t) return NULL;
    if (t->kind == TY_STR) return "str";
    if (t->kind == TY_PTR) return type_home(t->elem);
    if (t->kind == TY_STRUCT) return t->sd->mod;
    return NULL;
}
static int type_is_ptrish(Type *t) {
    return t && (t->kind==TY_PTR||t->kind==TY_STR||t->kind==TY_SLICE||t->kind==TY_ARR||t->kind==TY_FN);
}

/* ==========================================================================
 * 4. AST
 * ==========================================================================*/

enum {
    /* 表达式 */
    X_NUM, X_STR, X_ID, X_BIN, X_UN, X_CALL, X_INDEX, X_FIELD, X_ASSIGN,
    X_TERNARY, X_SIZEOF, X_NEW, X_NIL, X_TYPEARG,
    /* 语句 */
    S_DECL, S_IF, S_WHILE, S_FOR, S_RETURN, S_BLOCK, S_BREAK, S_CONT, S_DEFER,
    S_EXPR, S_EMPTY,
    /* 顶层 */
    D_GVAR, D_FN, D_TYPE, D_IMPORT
};

typedef struct Node Node;
struct Node {
    int kind, line;
    Type *ty;                 /* 表达式的类型（语义阶段填） */
    i64 num;                  /* X_NUM 的值 / X_BIN 的运算符 token kind */
    char *name;               /* 标识符、字段名、函数名 */
    Node *a, *b, *c;          /* 子节点 */
    Node **list; int nlist;   /* 语句列表 / 实参列表 / 参数列表 */
    int flag;                 /* 通用标记 */
    int fn;                   /* 解析后的被调函数下标 */
    int tyc;                  /* 已做类型检查 */
};

static Node *node(int kind, int line) {
    Node *n = xmalloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = kind; n->line = line;
    return n;
}
static void list_push(Node ***list, int *n, Node *x) {
    *list = realloc(*list, sizeof(Node*) * (*n + 1));
    (*list)[(*n)++] = x;
}

typedef struct {
    const char *text;
    size_t len;
    const char *path;
    const char *mod;
    int line;
    Token *T; int NT, p;
    int lead;      /* 1 = 本文件用引线语法（行首标记不参与表达式续行）*/
} Parser;

/* 索引越界防护：输入被截断（少个括号/引号）是日常，不能把解析器读飞。
   末尾永远是 TK_EOF，钳在这里就等于「干净地报 unexpected EOF」。 */
static Token *cur(Parser *P) {
    if (P->p >= P->NT) P->p = P->NT - 1;
    return &P->T[P->p];
}
static Token *nxt(Parser *P)  { return &P->T[P->p + 1 < P->NT ? P->p + 1 : P->NT - 1]; }
static int at(Parser *P, int k) { return P->T[P->p].kind == k; }

/* 报错用的 token 名字表：用指定初始化，跟枚举顺序解耦，加 token 不会错位 */
static const char *tok_name(int k) {
    static const char *n[] = {
        [TK_EOF]="文件结束", [TK_IDENT]="名字", [TK_NUM]="数字", [TK_STR]="字符串",
        [TK_CHAR]="字符", [TK_FN]="函数/fn", [TK_LET]="设/let", [TK_VAR]="可变/var",
        [TK_IF]="如果/if", [TK_ELIF]="另若/elif", [TK_ELSE]="否则/else",
        [TK_WHILE]="当/while", [TK_FOR]="循/for", [TK_IN]="于/in", [TK_BY]="步/by",
        [TK_RETURN]="返回/return", [TK_BREAK]="打断/break", [TK_CONTINUE]="继续/continue",
        [TK_DEFER]="缓行/defer", [TK_TYPE]="类型/type", [TK_STRUCT]="结构/struct",
        [TK_IMPORT]="引入/import", [TK_TRUE]="真/true", [TK_FALSE]="假/false",
        [TK_NULL]="空/null", [TK_AS]="as",
        [TK_LPAREN]="(", [TK_RPAREN]=")", [TK_LBRACK]="[", [TK_RBRACK]="]",
        [TK_LBRACE]="{", [TK_RBRACE]="}", [TK_COMMA]=",", [TK_COLON]=":",
        [TK_SEMI]="; 或 。", [TK_DOT]=". 或 的", [TK_DOTDOT]="..", [TK_ARROW]="-> 或 →",
        [TK_EQ]="=", [TK_EQEQ]="==", [TK_NEQ]="!=", [TK_LT]="<", [TK_GT]=">",
        [TK_LE]="<=", [TK_GE]=">=", [TK_PLUS]="+", [TK_MINUS]="-", [TK_STAR]="*",
        [TK_SLASH]="/", [TK_PERCENT]="%", [TK_AMP]="&", [TK_BAR]="|", [TK_CARET]="^",
        [TK_TILDE]="~", [TK_SHL]="<<", [TK_SHR]=">>", [TK_BANG]="! 或 非",
        [TK_QUEST]="?", [TK_PLUSEQ]="+=", [TK_MINUSEQ]="-=", [TK_STAREQ]="*=",
        [TK_SLASHEQ]="/=", [TK_PERCENTEQ]="%=", [TK_AMPEQ]="&=", [TK_BAREQ]="|=",
        [TK_CARETEQ]="^=", [TK_SHLEQ]="<<=", [TK_SHREQ]=">>=",
        [TK_ANDAND]="与/and", [TK_OROR]="或/or", [TK_PLUSPLUS]="++", [TK_MINUSMINUS]="--",
    };
    if (k >= 0 && k < (int)(sizeof n / sizeof n[0]) && n[k]) return n[k];
    return "?";
}

/* 报错时打印 token 文本：源文件里的非法 UTF-8 字节转成 \xHH。
   不这么做的话，一条错误消息本身就是乱码，终端上什么都看不清。
   用 4 个轮转缓冲，一条 die() 里可以安全用两次。 */
static const char *safe_text(const char *s) {
    static char ring[4][256]; static int rr;
    char *o = ring[rr = (rr + 1) & 3];
    if (!s) { o[0]='?'; o[1]=0; return o; }
    size_t j = 0;
    for (size_t i = 0; s[i] && j + 8 < sizeof ring[0]; ) {
        unsigned char c = (unsigned char)s[i];
        int need = c < 0x80 ? 0
                 : (c >= 0xC2 && c <= 0xDF) ? 1
                 : (c >= 0xE0 && c <= 0xEF) ? 2
                 : (c >= 0xF0 && c <= 0xF4) ? 3 : -1;
        int good = (need >= 0);
        for (int k = 1; good && k <= need; k++)
            if (!s[i+k] || ((unsigned char)s[i+k] & 0xC0) != 0x80) good = 0;
        if (!good) { j += (size_t)snprintf(o+j, 6, "\\x%02x", c); i++; continue; }
        for (int k = 0; k <= need; k++) o[j++] = s[i+k];
        i += (size_t)need + 1;
    }
    o[j] = 0;
    return o;
}

static Token *eat(Parser *P, int k) {
    if (P->p >= P->NT) P->p = P->NT - 1;
    if (P->T[P->p].kind != k) {
        Token *t = &P->T[P->p];
        die("%s:%d: 期望 %s，实际是 '%s'", P->path, t->line, tok_name(k), safe_text(t->text));
    }
    return &P->T[P->p++];
}
static int accept_tok(Parser *P, int k) {
    if (at(P, k)) { if (P->p < P->NT - 1) P->p++; return 1; }
    return 0;
}
static int at_noeol(Parser *P, int k) { return at(P,k) && P->T[P->p].line >= 0; }

/* 向前看一个 token（供 binop 循环使用） */

static Type *parse_type(Parser *P);
static Node *parse_expr(Parser *P);
static Node *parse_stmt(Parser *P);
static Node *parse_block(Parser *P);
static int lead_cut(Parser *P);

static int is_type_start(Parser *P) {
    Token *t = cur(P);
    if (t->kind == TK_IDENT) {
        if (P->p + 2 < P->NT && nxt(P)->kind == TK_DOT && P->T[P->p + 2].kind == TK_IDENT &&
            struct_lookup(P->T[P->p + 2].text)) return 1;
        if (!strcmp(t->text,"int")||!strcmp(t->text,"bool")||!strcmp(t->text,"byte")||
            !strcmp(t->text,"str")||!strcmp(t->text,"void")||!strcmp(t->text,"fnptr")||
            !strcmp(t->text,"整数")||!strcmp(t->text,"布尔")||!strcmp(t->text,"字节")||
            !strcmp(t->text,"文本")||!strcmp(t->text,"无")) return 1;
        if (struct_lookup(t->text)) return 1;
        if (alias_lookup(t->text)) return 1;
        return 0;
    }
    return t->kind == TK_STAR || t->kind == TK_LBRACK;
}

static Type *parse_type(Parser *P) {
    Token *t = cur(P);
    if (t->kind == TK_IDENT) {
        const char *n = t->text;
        /* 中文类型名：与 ASCII 名是同一个类型（别名，不是新类型） */
        if (!strcmp(n,"整数"))  { P->p++; return &T_INT; }
        if (!strcmp(n,"布尔"))  { P->p++; return &T_BOOL; }
        if (!strcmp(n,"字节"))  { P->p++; return &T_BYTE; }
        if (!strcmp(n,"文本"))  { P->p++; return &T_STR; }
        if (!strcmp(n,"无"))    { P->p++; return &T_VOID; }
        /* 模块限定类型名：list.List —— 取最后一段查结构体（结构名全局唯一） */
        if (P->p + 2 < P->NT && nxt(P)->kind == TK_DOT && P->T[P->p + 2].kind == TK_IDENT) {
            StructDef *sd2 = struct_lookup(P->T[P->p + 2].text);
            if (sd2) { P->p += 3; return type_struct(sd2); }
        }
        if (!strcmp(n,"int"))  { P->p++; return &T_INT; }
        if (!strcmp(n,"bool")) { P->p++; return &T_BOOL; }
        if (!strcmp(n,"byte")) { P->p++; return &T_BYTE; }
        if (!strcmp(n,"str"))  { P->p++; return &T_STR; }
        if (!strcmp(n,"void")) { P->p++; return &T_VOID; }
        if (!strcmp(n,"fnptr")){ P->p++; return type_ptr(&T_VOID); }   /* 宽松函数指针 */
        StructDef *sd = struct_lookup(n);
        if (sd) { P->p++; return type_struct(sd); }
        Type *al = alias_lookup(n);
        if (al) { P->p++; return al; }
        die("%s:%d: 未知类型 '%s'", P->path, t->line, n);
    }
    if (t->kind == TK_STAR) { P->p++; return type_ptr(parse_type(P)); }
    if (t->kind == TK_LBRACK) {
        P->p++;
        if (accept_tok(P, TK_RBRACK)) return type_slice(parse_type(P));   /* []T */
        Token *nt = eat(P, TK_NUM);
        eat(P, TK_RBRACK);
        if (nt->num <= 0 || nt->num > (1<<20)) die("%s:%d: 数组长度非法", P->path, t->line);
        return type_arr(parse_type(P), (int)nt->num);                     /* [N]T */
    }
    die("%s:%d: 这里需要类型，但看到别的", P->path, t->line);
    return NULL;
}

/* 往结构体里放一个字段（经典形式与引线形式共用） */
static void struct_add_field(Parser *P, StructDef *sd, Token *f, Type *ft) {
    if (sd->nfield >= 64) die("%s:%d: 结构体字段过多", P->path, f->line);
    int es = elem_size(ft);
    int align = es >= 8 ? 8 : (es == 4 ? 4 : (es == 2 ? 2 : 1));
    int off = (sd->size + align - 1) / align * align;
    sd->f[sd->nfield].name = f->text;
    sd->f[sd->nfield].ty = ft;
    sd->f[sd->nfield].off = off;
    sd->size = off + es;
    if (sd->size > 4080) die("%s:%d: 结构体字段过多，偏移超出立即数范围", P->path, f->line);
    sd->nfield++;
}

/* struct { a: int, b: byte } —— 字段填进已登记的 StructDef */
static void parse_struct_body_into(Parser *P, StructDef *sd) {
    eat(P, TK_LBRACE);
    while (!at(P, TK_RBRACE)) {
        Token *f = eat(P, TK_IDENT);
        eat(P, TK_COLON);
        Type *ft = parse_type(P);
        struct_add_field(P, sd, f, ft);
        accept_tok(P, TK_COMMA);
        accept_tok(P, TK_SEMI);
    }
    eat(P, TK_RBRACE);
    sd->size = (sd->size + 7) / 8 * 8;    /* 整体按 8 对齐，数组存放才不会错位 */
}

static Node *parse_primary(Parser *P) {
    Token *t = cur(P);
    int ln = t->line;
    switch (t->kind) {
        case TK_NUM: { P->p++; Node *n = node(X_NUM, ln); n->num = t->num; n->ty = &T_INT; return n; }
        case TK_STR: { P->p++; Node *n = node(X_STR, ln); n->name = t->text; n->flag = t->tlen;
                       n->ty = &T_STR; return n; }
        case TK_TRUE:  { P->p++; Node *n=node(X_NUM,ln); n->num=1; n->ty=&T_BOOL; return n; }
        case TK_FALSE: { P->p++; Node *n=node(X_NUM,ln); n->num=0; n->ty=&T_BOOL; return n; }
        case TK_NULL:  { P->p++; Node *n=node(X_NIL,ln); n->ty=type_ptr(&T_VOID); return n; }
        case TK_LPAREN: {
            P->p++; Node *e = parse_expr(P); eat(P, TK_RPAREN); return e;
        }
        case TK_LBRACK: {   /* 数组字面量 [1,2,3] -> 静态数组 */
            P->p++;
            Node *lit = node(X_NEW, ln);
            lit->a = NULL; lit->list = NULL; lit->nlist = 0;
            while (!at(P, TK_RBRACK)) {
                Node *e = parse_expr(P);
                list_push(&lit->list, &lit->nlist, e);
                if (!accept_tok(P, TK_COMMA)) break;
            }
            eat(P, TK_RBRACK);
            if (lit->nlist == 0) die("%s:%d: 空数组字面量需要类型标注", P->path, ln);
            lit->kind = X_NEW; lit->flag = 1;    /* flag=1 表示数组字面量 */
            return lit;
        }
        case TK_IDENT: {
            P->p++;
            Node *n = node(X_ID, ln); n->name = t->text;
            return n;
        }
        default:
            die("%s:%d: 表达式位置出现意外的 token '%s'（%s）", P->path, ln,
                safe_text(t->text), tok_name(t->kind));
    }
    return NULL;
}

/* 只有这几个内建函数允许在实参位写类型 */
static int type_arg_fn(const char *n) {
    return n && (!strcmp(n, "sizeof") || !strcmp(n, "alloc") ||
                 !strcmp(n, "slice") || !strcmp(n, "cast"));
}

static Node *parse_postfix(Parser *P) {
    Node *e = parse_primary(P);
    for (;;) {
        int ln = cur(P)->line;
        if (at(P, TK_LPAREN)) {
            P->p++;
            Node *call = node(X_CALL, ln);
            call->a = e; call->list = NULL; call->nlist = 0;
            while (!at(P, TK_RPAREN)) {
                /* 内建函数允许在实参位写类型：alloc(int, n) / sizeof(Vec3) */
                Node *arg;
                /* 只有第一个实参位允许写类型（sizeof/alloc/slice/cast 都是 T 在前），
                   否则 `str.slice(...)` 里的 str 会被误当成类型实参。 */
                if (e->kind == X_ID && type_arg_fn(e->name) && call->nlist == 0 && is_type_start(P)) {
                    arg = node(X_TYPEARG, ln);   /* 类型实参：只带类型，不生成代码 */
                    arg->ty = parse_type(P);
                } else {
                    arg = parse_expr(P);
                }
                list_push(&call->list, &call->nlist, arg);
                if (!accept_tok(P, TK_COMMA)) break;
            }
            eat(P, TK_RPAREN);
            e = call; continue;
        }
        if (at(P, TK_LBRACK)) {
            P->p++;
            Node *ix = node(X_INDEX, ln); ix->a = e; ix->b = parse_expr(P);
            eat(P, TK_RBRACK);
            e = ix; continue;
        }
        if (at(P, TK_DOT)) {
            P->p++;
            Token *f = eat(P, TK_IDENT);
            Node *fd = node(X_FIELD, ln); fd->a = e; fd->name = f->text;
            e = fd; continue;
        }
        if (at(P, TK_PLUSPLUS) || at(P, TK_MINUSMINUS)) {
            int op = cur(P)->kind; P->p++;
            /* ++/-- 规定为「加/减 1，表达式的值是自增后的新值」，
               这样不会有「同一子树被求值两次」的副作用陷阱。 */
            Node *as = node(X_ASSIGN, ln);
            as->a = e;
            as->b = node(X_NUM, ln); as->b->num = 1; as->b->b = NULL; as->b->ty = &T_INT;
            as->num = TK_EQ;
            as->flag = (op == TK_PLUSPLUS) ? TK_PLUS : TK_MINUS;
            e = as; continue;
        }
        break;
    }
    return e;
}

static Node *parse_unary(Parser *P) {
    int ln = cur(P)->line;
    int k = cur(P)->kind;
    if (k == TK_MINUS || k == TK_BANG || k == TK_TILDE || k == TK_STAR || k == TK_AMP) {
        P->p++;
        Node *n = node(k == TK_MINUS || k == TK_BANG || k == TK_TILDE ? X_UN : X_UN, ln);
        n->num = k;
        n->a = parse_unary(P);
        return n;
    }
    if (k == TK_PLUS) { P->p++; return parse_unary(P); }
    return parse_postfix(P);
}

/* 二元运算优先级表：数字越大结合越紧 */
static int prec_of(int k) {
    switch (k) {
        case TK_STAR: case TK_SLASH: case TK_PERCENT: return 12;
        case TK_PLUS: case TK_MINUS: return 11;
        case TK_SHL: case TK_SHR: return 10;
        case TK_LT: case TK_GT: case TK_LE: case TK_GE: return 9;
        case TK_EQEQ: case TK_NEQ: return 8;
        case TK_AMP: return 7;
        case TK_CARET: return 6;
        case TK_BAR: return 5;
        case TK_ANDAND: return 4;
        case TK_OROR: return 3;
        default: return 0;
    }
}
static Node *parse_bin(Parser *P, int minprec) {
    Node *lhs = parse_unary(P);
    for (;;) {
        if (lead_cut(P)) break;
        int k = cur(P)->kind;
        int pr = prec_of(k);
        if (!pr || pr < minprec) break;
        int ln = cur(P)->line;
        P->p++;
        Node *rhs = parse_bin(P, pr + 1);
        Node *n = node(X_BIN, ln); n->num = k; n->a = lhs; n->b = rhs;
        lhs = n;
    }
    return lhs;
}
static Node *parse_expr(Parser *P) {
    Node *e = parse_bin(P, 1);
    if (at(P, TK_QUEST) && !lead_cut(P)) {
        int ln = cur(P)->line; P->p++;
        Node *t = node(X_TERNARY, ln);
        t->a = e; t->b = parse_expr(P);
        eat(P, TK_COLON);
        t->c = parse_expr(P);
        return t;
    }
    return e;
}
static int assign_op_of(int k) {
    switch (k) {
        case TK_EQ: return TK_EQ;
        case TK_PLUSEQ: return TK_PLUS; case TK_MINUSEQ: return TK_MINUS;
        case TK_STAREQ: return TK_STAR; case TK_SLASHEQ: return TK_SLASH;
        case TK_PERCENTEQ: return TK_PERCENT; case TK_AMPEQ: return TK_AMP;
        case TK_BAREQ: return TK_BAR; case TK_CARETEQ: return TK_CARET;
        case TK_SHLEQ: return TK_SHL; case TK_SHREQ: return TK_SHR;
    }
    return 0;
}

static Node *parse_block(Parser *P) {
    int ln = cur(P)->line;
    eat(P, TK_LBRACE);
    Node *b = node(S_BLOCK, ln);
    while (!at(P, TK_RBRACE)) {
        if (at(P, TK_EOF)) die("%s:%d: 块没有闭合", P->path, ln);
        Node *s = parse_stmt(P);
        if (s) list_push(&b->list, &b->nlist, s);
    }
    eat(P, TK_RBRACE);
    return b;
}

static Node *parse_decl(Parser *P, int is_let) {
    int ln = cur(P)->line;
    P->p++;                                  /* let / var */
    Node *d = node(S_DECL, ln);
    d->flag = is_let;
    d->name = eat(P, TK_IDENT)->text;
    Type *t = NULL;
    if (accept_tok(P, TK_COLON)) t = parse_type(P);
    Node *init = NULL;
    if (accept_tok(P, TK_EQ)) init = parse_expr(P);
    if (!t && !init) die("%s:%d: '%s' 需要类型标注或初始值", P->path, ln, d->name);
    d->a = init; d->ty = t;
    accept_tok(P, TK_SEMI);
    return d;
}

static Node *parse_stmt(Parser *P) {
    int ln = cur(P)->line;
    switch (cur(P)->kind) {
        case TK_SEMI: P->p++; return NULL;
        case TK_LET:  return parse_decl(P, 1);
        case TK_VAR:  return parse_decl(P, 0);
        case TK_LBRACE: return parse_block(P);
        case TK_IF: {
            P->p++;
            Node *n = node(S_IF, ln);
            n->a = parse_expr(P);
            n->b = parse_block(P);
            if (at(P, TK_ELSE) || at(P, TK_ELIF)) {
                if (at(P, TK_ELIF)) { n->c = parse_stmt(P); }
                else { P->p++; n->c = parse_block(P); }
            }
            return n;
        }
        case TK_ELIF: {   /* else-if 链的一环 */
            P->p++;
            Node *n = node(S_IF, ln);
            n->a = parse_expr(P);
            n->b = parse_block(P);
            if (at(P, TK_ELSE) || at(P, TK_ELIF)) {
                if (at(P, TK_ELIF)) n->c = parse_stmt(P);
                else { P->p++; n->c = parse_block(P); }
            }
            return n;
        }
        case TK_WHILE: {
            P->p++;
            Node *n = node(S_WHILE, ln);
            n->a = parse_expr(P);
            n->b = parse_block(P);
            return n;
        }
        case TK_FOR: {
            P->p++;
            Node *n = node(S_FOR, ln);
            n->name = eat(P, TK_IDENT)->text;         /* 循环变量 */
            eat(P, TK_IN);
            n->a = parse_expr(P);                      /* 起点 */
            if (accept_tok(P, TK_DOTDOT)) {
                n->b = parse_expr(P);                  /* 终点（不含） */
            } else {
                /* `for x in n { }` = for x in 0..n */
                Node *z = node(X_NUM, ln); z->num = 0; z->ty = &T_INT;
                Node *hi = n->a; n->a = z; n->b = hi;
            }
            n->c = NULL;
            if (accept_tok(P, TK_BY)) n->c = parse_expr(P);   /* 步长 */
            Node *body = parse_block(P);
            list_push(&n->list, &n->nlist, body);
            return n;
        }
        case TK_RETURN: {
            P->p++;
            Node *n = node(S_RETURN, ln);
            if (!at(P, TK_SEMI) && !at(P, TK_RBRACE) && !at(P, TK_EOF) &&
                cur(P)->line == ln)
                n->a = parse_expr(P);
            accept_tok(P, TK_SEMI);
            return n;
        }
        case TK_BREAK:    P->p++; accept_tok(P, TK_SEMI); return node(S_BREAK, ln);
        case TK_CONTINUE: P->p++; accept_tok(P, TK_SEMI); return node(S_CONT, ln);
        case TK_DEFER: {
            P->p++;
            Node *n = node(S_DEFER, ln);
            n->a = parse_stmt(P);
            if (!n->a) die("%s:%d: defer 后面需要一条语句", P->path, ln);
            return n;
        }
        default: {
            Node *e = parse_expr(P);
            int ao = assign_op_of(cur(P)->kind);
            if (ao) {
                P->p++;
                Node *rhs = parse_expr(P);
                Node *n = node(X_ASSIGN, ln);
                n->a = e;
                n->b = rhs;
                n->num = TK_EQ;
                n->flag = ao;              /* 复合赋值运算符；TK_EQ 表示普通赋值 */
                accept_tok(P, TK_SEMI);
                return n;
            }
            accept_tok(P, TK_SEMI);
            Node *n = node(S_EXPR, ln); n->a = e;
            return n;
        }
    }
}

/* ==========================================================================
 * 4.5 引线语法（Lead Syntax）—— 翎的正式代码形式
 *
 * 每个逻辑行以「一个标记字符 + 一个空格」开头，标记决定这一行是什么：
 *
 *   @ 声明变量        @ n int = 0         @ n = 0      @ n int
 *   $ 赋值            $ n = n + 1
 *   ! 调用            ! io.println("hi")
 *   > 引入模块        > io
 *   = 定义函数        = add(a int b int) int
 *   : 定义类型        : Point
 *   ^ 返回            ^ 0
 *   ? 条件            ? n > 0
 *   \ 否则            \
 *   ~ 循环 / 跳出     ~ i < 10    ~ (跳出)    ~ (继续)
 *   * 遍历            * i in items
 *   # 注释            # 到行尾
 *
 * 缩进部分即上一条块语句的函数体 / 循环体 / 条件分支体（同 Python 的空格规则，
 * 不引入任何特殊符号）。标记只在「逻辑行首」有专义：行中的 * ~ > ? : = 还是
 * 原来的运算符，所以 v1.0/v1.3 的写法照旧能跑，两种形式也能混着写。
 * ==========================================================================*/

static int lead_is_mark(Parser *P) {
    Token *t = cur(P);
    if (!t->bol) return 0;
    switch (t->kind) {
        case TK_AT: case TK_DOLLAR: case TK_BACKSLASH:
        case TK_BANG: case TK_GT: case TK_CARET: case TK_EQ:
        case TK_COLON: case TK_QUEST: case TK_TILDE: case TK_STAR:
            return 1;
        default: return 0;
    }
}

/* 引线语法的判据：任一逻辑行首 token 是 ^ $ \ @ 之一。
   这四个字符在经典形式里绝不可能出现在行首（^/\/@ 不是运算符，
   $ 在经典形式里根本不认识），所以判据是干净的、不会误判。 */
static int lead_style(Token *T, int NT) {
    for (int i = 0; i < NT; i++)
        if (T[i].bol && (T[i].kind == TK_CARET || T[i].kind == TK_DOLLAR ||
                         T[i].kind == TK_BACKSLASH || T[i].kind == TK_AT))
            return 1;
    return 0;
}

/* 行首标记的 token 种类集合（引线语法里它们只在「语句开头」有专义） */
static int lead_marker_kind(int k) {
    switch (k) {
        case TK_AT: case TK_DOLLAR: case TK_BACKSLASH:
        case TK_BANG: case TK_GT: case TK_CARET: case TK_EQ:
        case TK_COLON: case TK_QUEST: case TK_TILDE: case TK_STAR:
            return 1;
        default: return 0;
    }
}
/* 表达式的「续行守卫」：在引线文件里，行首标记一律不当作中缀/后缀运算符，
   否则 `^ 0`（返回）会被上一行吃成异或（这个坑真踩过：报「void 与 int 异或」）。 */
static int lead_cut(Parser *P) {
    return P->lead && cur(P)->bol && lead_marker_kind(cur(P)->kind);
}

/* ── 引线语法的解析器 ─────────────────────────────────────────────────── */

static Node *lead_stmt(Parser *P);
static Node *lead_decl(Parser *P);

/* 逻辑行是否结束：下一个 token 是逻辑行首，或已到文件末尾 */
static int lead_eol(Parser *P) { return at(P, TK_EOF) || cur(P)->bol; }

/* 本行不该有剩余 token，多出来就是写错了（报错精确到列） */
static void lead_skip_eol(Parser *P) {
    while (!lead_eol(P)) {
        Token *t = cur(P);
        die("%s:%d: 这一行末尾多了 '%s'（第 %d 列）", P->path, t->line,
            safe_text(t->text), t->col);
    }
}

/* 取「本行之后、缩进更深的所有标记行」作为块 */
static void lead_block(Parser *P, int parent_indent, Node ***out, int *nout) {
    int m = -1;
    while (!at(P, TK_EOF)) {
        Token *t = cur(P);
        if (t->col <= parent_indent) break;
        if (m < 0) m = t->col;
        if (t->col != m)
            die("%s:%d: 缩进不一致（这一行第 %d 列，块内上一行第 %d 列）",
                P->path, t->line, t->col, m);
        Node *s = lead_stmt(P);
        if (s && s->kind != S_EMPTY) list_push(out, nout, s);
    }
}

/* ── 顶层解析 ──
   顶层只认四类声明。`= 函数` 是唯一「以运算符开头」的声明，所以它允许出现在
   任何位置（行首就是块结束后的新函数）。其余标记若出现在块结束之后，就说明
   这一行的缩进写错了——报错时把两条线索都给出：行号 + 该给的缩进。 */
static void lead_parse_file(Parser *P, Node ***decls, int *ndecls) {
    P->lead = 1;                     /* 开启续行守卫：行首标记不参与表达式 */
    int last_body_col = -1;          /* 上一个块体的缩进，用于诊断 */
    while (!at(P, TK_EOF)) {
        Token *t = cur(P);
        if (lead_is_mark(P)) {
            Node *d = lead_decl(P);
            if (d) {
                if (d->kind == D_FN) last_body_col = -1;
                list_push(decls, ndecls, d);
                continue;
            }
        }
        (void)last_body_col;
        die("%s:%d: 顶层只允许 '> 引入' / '= 函数' / ': 类型' / '@ 变量'。\n"
            "  看到的是 '%s'——如果这是函数体里的语句，说明它的缩进和函数体其它行不一致；\n"
            "  如果这是新函数，请用 '= 名字(参数) 返回类型' 起头。",
            P->path, t->line, safe_text(t->text));
    }
}

/* 参数表：`a int b int` 或 `a.int, b.int` 都认 */
static void lead_params(Parser *P, Node *d, Type *ft) {
    char *pn[64]; Type *pt[64];
    int np = 0;
    while (!at(P, TK_RPAREN) && !at(P, TK_RBRACE) && !lead_eol(P)) {
        if (np >= 64) die("%s:%d: 参数过多", P->path, cur(P)->line);
        pn[np] = eat(P, TK_IDENT)->text;
        if (!accept_tok(P, TK_DOT)) accept_tok(P, TK_COLON);
        pt[np] = parse_type(P);
        np++;
        if (accept_tok(P, TK_COMMA)) continue;
    }
    ft->pars = xmalloc(sizeof(Type*) * (np ? np : 1)); ft->npars = np;
    for (int i = 0; i < np; i++) ft->pars[i] = pt[i];
    d->list = xmalloc(sizeof(Node*) * (np ? np : 1)); d->nlist = 0;
    for (int i = 0; i < np; i++) {              /* 参数名放进 list[0..np) */
        Node *nm = node(X_ID, d->line); nm->name = pn[i]; nm->ty = pt[i];
        list_push(&d->list, &d->nlist, nm);
    }
    d->flag = np;
}

/* 登记一个结构体（允许自引用，与经典形式一致） */
static StructDef *lead_struct(Parser *P, const char *name) {
    StructDef *sd = struct_lookup(name);
    if (!sd) {
        if (g_nstructs >= 256) die("too many structs");
        sd = xmalloc(sizeof(StructDef));
        memset(sd, 0, sizeof *sd);
        sd->name = xstrdup(name); sd->mod = P->mod;
        g_structs[g_nstructs++] = sd;
    }
    return sd;
}

/* 缩进形式的类型体：每行 `字段名 类型` */
static void lead_struct_body(Parser *P, int parent_indent, StructDef *sd) {
    int m = -1;
    while (!at(P, TK_EOF)) {
        Token *t = cur(P);
        if (t->col <= parent_indent) break;
        if (m < 0) m = t->col;
        if (t->col != m)
            die("%s:%d: 类型体的缩进不一致（这一行第 %d 列，上一行第 %d 列）",
                P->path, t->line, t->col, m);
        Token *f = eat(P, TK_IDENT);
        accept_tok(P, TK_COLON);
        Type *ft = parse_type(P);
        struct_add_field(P, sd, f, ft);
    }
    sd->size = (sd->size + 7) / 8 * 8;
}

static Node *lead_stmt(Parser *P);

/* 把「更深缩进的一整块」收成一个 S_BLOCK 节点（控制流语句的体都放这里） */
static Node *lead_block_node(Parser *P, int parent_indent, int ln) {
    Node *b = node(S_BLOCK, ln);
    lead_block(P, parent_indent, &b->list, &b->nlist);
    return b;
}

/* 顶层的 `\` 分支：`\` 单独一行是「否则」，`\ 条件` 是「否则若」，可继续链。 */
static Node *lead_else(Parser *P, int ind) {
    if (!(at(P, TK_BACKSLASH) && cur(P)->bol && cur(P)->col >= ind)) return NULL;
    int bind = cur(P)->col;
    if (bind != ind)
        die("%s:%d: 这个 '\\' 应该和它的 '?' 对齐（都在第 %d 列）",
            P->path, cur(P)->line, ind);
    int ln = cur(P)->line;
    P->p++;
    if (!lead_eol(P)) {                                 /* `\ 条件` —— 否则若 */
        Node *n = node(S_IF, ln);
        n->a = parse_expr(P);
        n->b = lead_block_node(P, bind, ln);
        n->c = lead_else(P, bind);
        return n;
    }
    Node *blk = node(S_BLOCK, ln);                      /* `\` —— 否则 */
    lead_block(P, bind, &blk->list, &blk->nlist);
    return blk;
}

/* 顶层声明：不是声明就返回 NULL。
   `= 函数` 的标记是等号，而等号在行中仍是赋值——所以这里只对等号放宽 bol。 */
static Node *lead_decl(Parser *P) {
    Token *t = cur(P);
    if (!t->bol && t->kind != TK_EQ) return NULL;
    int ln = t->line;
    if (t->kind == TK_GT) {                             /* > io  —— 引入模块 */
        P->p++;
        if (at(P, TK_STR)) {
            Token *s = eat(P, TK_STR);
            Node *d = node(D_IMPORT, ln); d->name = s->text; return d;
        }
        Token *id = eat(P, TK_IDENT);
        Node *d = node(D_IMPORT, ln); d->name = id->text;
        return d;
    }
    if (t->kind == TK_EQ) {                             /* = add(a int b int) int */
        P->p++;
        Node *d = node(D_FN, ln);
        d->name = eat(P, TK_IDENT)->text;
        Type *ft = type_new(TY_FN);
        ft->name = d->name;
        d->ty = ft;
        if (at(P, TK_LPAREN)) {
            P->p++;
            lead_params(P, d, ft);
            eat(P, TK_RPAREN);
        } else {
            ft->pars = xmalloc(sizeof(Type*)); ft->npars = 0;
            d->list = xmalloc(sizeof(Node*)); d->nlist = 0;
            d->flag = 0;
        }
        ft->ret = is_type_start(P) ? parse_type(P) : &T_VOID;
        Node *body = node(S_BLOCK, ln);
        lead_block(P, t->col, &body->list, &body->nlist);
        list_push(&d->list, &d->nlist, body);           /* 最后一项是函数体 */
        return d;
    }
    if (t->kind == TK_COLON) {                          /* : Point / : Point { ... } */
        P->p++;
        Node *d = node(D_TYPE, ln);
        d->name = eat(P, TK_IDENT)->text;
        if (accept_tok(P, TK_EQ)) accept_tok(P, TK_STRUCT);
        int indented = cur(P)->bol && cur(P)->col > t->col;
        if (at(P, TK_LBRACE) || at(P, TK_STRUCT) || indented) {
            accept_tok(P, TK_STRUCT);
            StructDef *sd = lead_struct(P, d->name);
            d->ty = type_struct(sd);
            if (indented) lead_struct_body(P, t->col, sd);
            else parse_struct_body_into(P, sd);
        } else {
            d->ty = parse_type(P);
            alias_add(d->name, d->ty);
        }
        return d;
    }
    if (t->kind == TK_AT || t->kind == TK_DOLLAR) {     /* @ n int = 0 —— 全局变量 */
        P->p++;
        Node *d = node(D_GVAR, ln);
        d->flag = 0;
        d->name = eat(P, TK_IDENT)->text;
        Type *ty = is_type_start(P) ? parse_type(P) : NULL;
        Node *init = NULL;
        /* 初值的 '=' 必须在同一行：下一行行首的 '=' 是「定义函数」标记，
           不加这道闸门的话 `@ g *list.List` 会把下一行的 `= main() int` 吃成初值 */
        if (at(P, TK_EQ) && !cur(P)->bol) { P->p++; init = parse_expr(P); }
        if (!ty && !init)
            die("%s:%d: 全局变量 '%s' 需要类型标注或初值", P->path, ln, d->name);
        d->a = init; d->ty = ty;
        return d;
    }
    return NULL;
}

/* 一条「标记行」语句 */
static Node *lead_stmt(Parser *P) {
    Token *mk = cur(P);
    int ln = mk->line, ind = mk->col, k = mk->kind;
    P->p++;
    switch (k) {
        case TK_AT: {                                   /* @ 名字 [类型] [= 初值] —— 声明 */
            Node *d = node(S_DECL, ln);
            d->flag = 0;                                /* @ = 可重新赋值的变量 */
            d->name = eat(P, TK_IDENT)->text;
            Type *ty = is_type_start(P) ? parse_type(P) : NULL;
            Node *init = NULL;
            /* 同顶层：'=' 必须同行，不能被下一行的函数定义标记骗走 */
            if (at(P, TK_EQ) && !cur(P)->bol) { P->p++; init = parse_expr(P); }
            if (!ty && !init) {
                if (at(P, TK_IDENT))
                    die("%s:%d: 未知类型 '%s'（写法：@ 名字 类型 = 初值）",
                        P->path, ln, safe_text(cur(P)->text));
                die("%s:%d: '@ %s' 需要类型标注或初始值（@ 名字 类型 = 初值）",
                    P->path, ln, d->name);
            }
            d->a = init; d->ty = ty;
            return d;
        }
        case TK_DOLLAR: {                               /* $ 左值 = 值 —— 赋值 */
            Node *e = parse_expr(P);
            int ao = cur(P)->bol ? 0 : assign_op_of(cur(P)->kind);
            if (!ao) die("%s:%d: '$' 后面需要赋值（=、+=、-= …；赋值号要和左值同行）",
                         P->path, ln);
            P->p++;
            Node *rhs = parse_expr(P);
            Node *n = node(X_ASSIGN, ln);
            n->a = e; n->b = rhs; n->num = TK_EQ; n->flag = ao;
            lead_skip_eol(P);
            return n;
        }
        case TK_BANG: {                                 /* ! 调用 */
            Node *e = parse_expr(P);
            lead_skip_eol(P);
            Node *n = node(S_EXPR, ln); n->a = e;
            return n;
        }
        case TK_CARET: {                                /* ^ 返回 */
            Node *n = node(S_RETURN, ln);
            if (!lead_eol(P)) n->a = parse_expr(P);
            return n;
        }
        case TK_TILDE: {                                /* ~ 循环 / 跳出 / 继续 */
            if (at(P, TK_LPAREN)) {
                P->p++;
                Token *w = cur(P);
                if (w->kind == TK_BREAK || w->kind == TK_CONTINUE) P->p++;
                else w = eat(P, TK_IDENT);
                eat(P, TK_RPAREN);
                if (w->kind == TK_BREAK || !strcmp(w->text, "跳出") || !strcmp(w->text, "break"))
                    return node(S_BREAK, ln);
                if (w->kind == TK_CONTINUE || !strcmp(w->text, "继续") || !strcmp(w->text, "continue"))
                    return node(S_CONT, ln);
                die("%s:%d: 循环括号里只能写 跳出 / 继续，看到 '%s'",
                    P->path, ln, safe_text(w->text));
            }
            Node *n = node(S_WHILE, ln);
            n->a = parse_expr(P);
            n->b = lead_block_node(P, ind, ln);
            return n;
        }
        case TK_STAR: {                                 /* * 遍历 */
            Node *n = node(S_FOR, ln);
            n->name = eat(P, TK_IDENT)->text;
            eat(P, TK_IN);
            n->a = parse_expr(P);
            if (accept_tok(P, TK_DOTDOT)) {
                n->b = parse_expr(P);
            } else {                                    /* `* i in n` 等价 `* i in 0..n` */
                Node *z = node(X_NUM, ln); z->num = 0; z->ty = &T_INT;
                Node *hi = n->a; n->a = z; n->b = hi;
            }
            n->c = NULL;
            if (accept_tok(P, TK_BY)) n->c = parse_expr(P);
            list_push(&n->list, &n->nlist, lead_block_node(P, ind, ln));
            return n;
        }
        case TK_QUEST: {                                /* ? 条件（可跟多个 \ 分支） */
            Node *n = node(S_IF, ln);
            n->a = parse_expr(P);
            n->b = lead_block_node(P, ind, ln);
            n->c = lead_else(P, ind);
            return n;
        }
        case TK_BACKSLASH:                              /* 落单的 否则 */
            die("%s:%d: 这个 '\\' 没有配对的 '?'。'\\' 必须与它的 '?' 写在同一列。",
                P->path, ln);
        default:
            die("%s:%d: 这一行要以标记开头，但现在看到的是 '%s'。\n"
                "    块内可用的标记：@ 声明   $ 赋值   ! 调用   ? 条件   \\ 否则\n"
                "                     ~ 循环/跳出/继续   * 遍历   ^ 返回\n"
                "    （'=' 定义函数 / ':' 定义类型 / '>' 引入模块 只写在最外层，不缩进）",
                P->path, ln, safe_text(mk->text));
    }
    return NULL;
}

static void parse_file(Parser *P, Node ***decls, int *ndecls) {

    while (!at(P, TK_EOF)) {
        int ln = cur(P)->line;
        if (at_noeol(P, TK_IMPORT)) {
            P->p++;
            Token *s = eat(P, TK_STR);
            Node *d = node(D_IMPORT, ln); d->name = s->text;
            list_push(decls, ndecls, d);
            accept_tok(P, TK_SEMI);
            continue;
        }
        if (at_noeol(P, TK_TYPE)) {
            P->p++;
            Node *d = node(D_TYPE, ln);
            d->name = eat(P, TK_IDENT)->text;
            eat(P, TK_EQ);
            if (at(P, TK_STRUCT)) {
                P->p++;
                /* 名字多半已由预扫描登记过；这里只填字段（允许自引用与先用后写） */
                StructDef *sd = struct_lookup(d->name);
                if (sd && (sd->nfield != 0 || sd->size != 0))
                    die("%s:%d: 类型 '%s' 重复定义", P->path, ln, d->name);
                if (!sd) {
                    if (g_nstructs >= 256) die("too many structs");
                    sd = xmalloc(sizeof(StructDef));
                    memset(sd, 0, sizeof *sd);
                    sd->name = d->name;
                    sd->mod = P->mod;
                    g_structs[g_nstructs++] = sd;
                }
                Type *self = type_struct(sd);
                parse_struct_body_into(P, sd);
                d->ty = self;
            } else {
                d->ty = parse_type(P);
                alias_add(d->name, d->ty);      /* 类型别名 */
            }
            list_push(decls, ndecls, d);
            accept_tok(P, TK_SEMI);
            continue;
        }
        if (at_noeol(P, TK_FN)) {
            P->p++;
            Node *d = node(D_FN, ln);
            d->name = eat(P, TK_IDENT)->text;
            char *pn[64]; Type *pt[64];
            int np = 0;
            eat(P, TK_LPAREN);
            while (!at(P, TK_RPAREN)) {
                if (np >= 64) die("%s:%d: 参数过多", P->path, cur(P)->line);
                pt[np] = NULL; pn[np] = eat(P, TK_IDENT)->text;
                eat(P, TK_COLON);
                pt[np] = parse_type(P);
                np++;
                if (!accept_tok(P, TK_COMMA)) break;
            }
            eat(P, TK_RPAREN);
            Type *ft = type_new(TY_FN);
            ft->pars = xmalloc(sizeof(Type*)*(np?np:1)); ft->npars = np;
            ft->name = d->name;
            for (int i = 0; i < np; i++) { ft->pars[i] = pt[i]; }
            d->ty = ft;
            d->list = xmalloc(sizeof(Node*) * (np ? np : 1)); d->nlist = 0;
            for (int i = 0; i < np; i++) {          /* 参数名放进 list[0..np) */
                Node *nm = node(X_ID, ln); nm->name = pn[i]; nm->ty = pt[i];
                list_push(&d->list, &d->nlist, nm);
            }
            d->flag = np;
            if (accept_tok(P, TK_ARROW)) d->c = NULL, ft->ret = parse_type(P);
            else ft->ret = &T_VOID;
            Node *body = parse_block(P);
            list_push(&d->list, &d->nlist, body);   /* 最后一项是函数体 */
            list_push(decls, ndecls, d);
            continue;
        }
        if (at_noeol(P, TK_LET) || at_noeol(P, TK_VAR)) {
            Node *d = parse_decl(P, cur(P)->kind == TK_LET);
            d->kind = D_GVAR;
            list_push(decls, ndecls, d);
            continue;
        }
        die("%s:%d: 顶层只允许 import / type / fn / let / var，看到 '%s'",
            P->path, ln, cur(P)->text ? cur(P)->text : "?");
    }
}

/* ==========================================================================
 * 5. 符号表 / 数据项 / 标签登记
 * ==========================================================================*/

enum { MAXLOCALS = 512, MAXGLOBALS = 512, MAXFUNCS = 512 };

typedef struct {
    char *name; Type *ty;
    int off;        /* 相对 x29 的负偏移 */
    int size;
    int islet;
    int byref;      /* 1 = 该槽里存的是调用方对象的地址（聚合类型形参） */
} Local;

typedef struct {
    char *name;
    Type *ty;
    int label;      /* 数据地址标签 */
    int item;       /* 数据项编号 */
    int is_const;
    Node *init;
    int resolved;
} Global;

typedef struct {
    char *name;
    Type *ty;       /* TY_FN */
    int label;
    Node *body;     /* S_BLOCK */
    char **pnames;
    int mod;
    int line;
    int defined;
    int generated;
    int referenced;   /* 被任意地方引用过（含死函数里的调用） */
    int live;         /* 从入口可达闭包后的结果 */
    int label_owner_fn;
} Func;

static Local   g_local[MAXLOCALS];  static int g_nlocal;

/* ── 让人看得懂的报错 ──────────────────────────────────────────────────
   「未定义 x」这种消息对新手毫无帮助：真正的原因往往是「该用 @ 却写了 $」。
   这里在报错时多查一步，直接给出能照做的改法。                        */
/* 前置声明：这几个查找函数定义在下面 */
static int local_find(const char *name);
static int glob_find(const char *name);
static int func_find(const char *name);
static int mod_find(const char *name);

static int name_nowhere(const char *n) {
    if (local_find(n) >= 0) return 0;
    if (glob_find(n) >= 0) return 0;
    if (func_find(n) >= 0) return 0;
    if (mod_find(n) >= 0) return 0;
    return 1;
}


/* 注意：返回的是仍带 %d/%s 的格式串，交给 die() 去格式化 */
static const char *undef_hint(const char *n) {
    static char buf[1024];
    if (g_nlocal > 0) {
        /* 已经声明过别的变量 —— 多半是名字写错了，列出来让他自己对 */
        char names[512]; names[0] = 0; size_t used = 0;
        int shown = 0;
        for (int i = 0; i < g_nlocal && shown < 12; i++) {
            if (g_local[i].name[0] == '#') continue;  /* 编译器内部名，别给用户看 */
            size_t l = strlen(g_local[i].name);
            if (used + l + 3 >= sizeof names) break;
            if (used) { names[used++] = ','; names[used++] = ' '; }
            memcpy(names + used, g_local[i].name, l); used += l;
            names[used] = 0; shown++;
        }
        if (shown) {
            snprintf(buf, sizeof buf,
                "翎:%%d: 未定义 '%%s'\n"
                "    当前作用域里已声明的名字（看看是不是写错了）：\n"
                "        %s\n"
                "    如果是新变量，先声明：'@ %s int = 值'。", names, n);
            return buf;
        }
    }
    if (name_nowhere(n)) {
        snprintf(buf, sizeof buf,
            "翎:%%d: 未定义 '%%s'\n"
            "    这个名字从头到尾没声明过。新建变量要用 '@'，不是 '$'：\n"
            "        @ %s int = 3      ← 声明（新建一个）\n"
            "        $ %s = 5          ← 赋值（改一个已经有的）\n"
            "    如果它是库函数，先在文件最上方写 '> 模块名' 引入。", n, n);
        return buf;
    }
    snprintf(buf, sizeof buf, "翎:%%d: 未定义 '%%s'");
    return buf;
}
static Global  g_glob[MAXGLOBALS];  static int g_nglob;
static Func    g_func[MAXFUNCS];    static int g_nfunc;

/* 数据项：rodata / data / bss */
enum { SEG_TEXT = 0, SEG_RO, SEG_DATA, SEG_BSS };
typedef struct {
    int seg; Buf bytes; int align; int label; int size;   /* bss 只有 size */
} Item;
static Item g_item[4096]; static int g_nitem;

/* 段内子位置标签（给 IAT 槽这种「数据项内部」的地址用），layout() 里解析 */
typedef struct { int id; int item; u64 off; } SubLbl;
static SubLbl g_sublbl[512]; static int g_nsub;
static void lbl_in_item(int id, int item, u64 off) {
    if (g_nsub >= 512) die("too many sub labels");
    g_sublbl[g_nsub++] = (SubLbl){ id, item, off };
}

/* 标签登记：codegen 期间记录相对位置，布局完成后换算绝对地址 */
typedef struct { int id; int item; size_t off; int seg; } LblRef;
static LblRef g_lbls[32768]; static int g_nlbls;
static void lbl_record(int id, int seg, int item, size_t off) {
    if (g_silent) return;
    if (g_nlbls >= 32768) die("too many labels");
    g_lbls[g_nlbls++] = (LblRef){id, item, off, seg};
}
static void lbl_text(int id)   { lbl_record(id, SEG_TEXT, -1, TEXT.len); }

static int item_new(int seg, int align) {
    if (g_nitem >= 4096) die("too many data items");
    Item *it = &g_item[g_nitem];
    memset(it, 0, sizeof *it);
    it->seg = seg; it->align = align; it->label = label_new();
    return g_nitem++;
}
static int item_label(int idx) { return g_item[idx].label; }

/* -------------------------------------------------------- 名称解析 */
static const char *g_curmod = "main";

static int func_find(const char *name) {
    char buf[256];
    for (int i = 0; i < g_nfunc; i++)
        if (!strcmp(g_func[i].name, name)) return i;
    snprintf(buf, sizeof buf, "%s.%s", g_curmod, name);
    for (int i = 0; i < g_nfunc; i++)
        if (!strcmp(g_func[i].name, buf)) return i;
    return -1;
}
static int glob_find(const char *name) {
    char buf[256];
    for (int i = 0; i < g_nglob; i++)
        if (!strcmp(g_glob[i].name, name)) return i;
    snprintf(buf, sizeof buf, "%s.%s", g_curmod, name);
    for (int i = 0; i < g_nglob; i++)
        if (!strcmp(g_glob[i].name, buf)) return i;
    return -1;
}
static int local_find(const char *name) {
    for (int i = g_nlocal - 1; i >= 0; i--)
        if (!strcmp(g_local[i].name, name)) return i;
    return -1;
}
static int struct_field(StructDef *sd, const char *name, int *off, Type **ty) {
    for (int i = 0; i < sd->nfield; i++)
        if (!strcmp(sd->f[i].name, name)) { *off = sd->f[i].off; *ty = sd->f[i].ty; return 1; }
    return 0;
}

/* ==========================================================================
 * 6. 代码生成
 * ==========================================================================*/

static int g_frame;            /* 本函数局部区大小（字节） */
static int g_ret_label;        /* 当前函数的出口标签 */
static Func *g_curfn;
static int g_edept;   /* 当前表达式栈深度（8 字节/槽） */

static int new_local_ex(const char *name, Type *ty, int byref) {
    if (g_nlocal >= MAXLOCALS) die("局部变量过多");
    Local *l = &g_local[g_nlocal];
    l->byref = byref;
    l->islet = 0;
    l->name = (char*)name;
    l->ty = ty;
    int sz = (ty->kind == TY_BYTE) ? 8 : type_size(ty);   /* 标量槽位统一 8 字节 */
    sz = (sz + 7) / 8 * 8;
    g_frame += sz;
    l->size = sz;
    l->off = -g_frame;   /* 保存对在 [x29, x29+16)，局部区从 x29 往下长 */
    g_nlocal++;
    return g_nlocal - 1;
}
static int new_local(const char *name, Type *ty) { return new_local_ex(name, ty, 0); }

static void emit_addr_of_lvalue(Node *e);     /* 结果（地址）在 x0 */
static void gen_stmt(Node *s);
static void gen_func(Func *f);



/* 内建函数表 */
enum {
    BI_NONE = 0, BI_SIZEOF, BI_ADDR_OF, BI_SVC, BI_HEAP_BASE, BI_HEAP_SIZE,
    BI_CAST, BI_ALLOC, BI_SLICE, BI_ASSERT, BI_TRAP, BI_LEN, BI_PTR_ADD,
    BI_MEMCPY, BI_CALL_IMPORT, BI_OS_KIND, BI_OS_NAME,
    BI_RAW_ARGC, BI_RAW_ARGV, BI_RAW_ENVP, BI_LING_DEPS, BI_LING_VERSION
};
/* Windows 导入项：名字 -> 跳板标签 */
typedef struct { char *name; int label; int iat_label; int ordinal; } Import;
static Import g_imp[64]; static int g_nimp;
static int g_imp_made[64];
static int idata_item = -1;
static int import_find_or_add(const char *name) {
    for (int i = 0; i < g_nimp; i++) if (!strcmp(g_imp[i].name, name)) return i;
    if (g_nimp >= 64) die("导入项过多");
    g_imp[g_nimp].name = xstrdup(name);
    g_imp[g_nimp].label = label_new();
    g_imp[g_nimp].iat_label = label_new();
    g_imp[g_nimp].ordinal = -1;
    return g_nimp++;
}
static int builtin_id(const char *name);
static const struct { const char *name; int id; } BUILTIN_MAP[] = {
    { "sizeof", BI_SIZEOF }, { "addr_of", BI_ADDR_OF }, { "sys_raw", BI_SVC },
    { "heap_base", BI_HEAP_BASE }, { "heap_size", BI_HEAP_SIZE }, { "cast", BI_CAST },
    { "alloc", BI_ALLOC }, { "slice", BI_SLICE }, { "assert", BI_ASSERT },
    { "trap", BI_TRAP }, { "len", BI_LEN }, { "ptr_add", BI_PTR_ADD },
    { "memcpy", BI_MEMCPY }, { "call_import", BI_CALL_IMPORT },
    { "os_kind", BI_OS_KIND }, { "os_name", BI_OS_NAME },
    { "raw_argc", BI_RAW_ARGC }, { "raw_argv", BI_RAW_ARGV }, { "raw_envp", BI_RAW_ENVP },
    { "ling_deps", BI_LING_DEPS }, { "ling_version", BI_LING_VERSION },
    { NULL, 0 }
};

static int builtin_id(const char *name) {
    for (int i = 0; BUILTIN_MAP[i].name; i++)
        if (!strcmp(BUILTIN_MAP[i].name, name)) return BUILTIN_MAP[i].id;
    return 0;
}

/* 内建函数的元数（最少、最多；最多为 -1 表示不设上限）。
   代码生成是按下标硬读 e->list[0..k] 的：少给一个实参就是**越界读 AST**，
   轻则算出垃圾、重则段错误，而且报错点离出错行很远。所以元数必须在类型检查
   阶段就卡死。这张表就是唯一的真源 —— 加内建的时候一起改。 */
static void builtin_arity(int bid, int *lo, int *hi) {
    *lo = 0; *hi = 0;
    switch (bid) {
        case BI_SIZEOF:  *lo = *hi = 1; break;   /* sizeof(T) */
        case BI_ADDR_OF: *lo = *hi = 1; break;
        case BI_CAST:    *lo = *hi = 2; break;   /* cast(T, x) */
        case BI_ALLOC:   *lo = 1; *hi = 2; break;/* alloc(T) / alloc(T, n) */
        case BI_SLICE:   *lo = *hi = 2; break;   /* slice(T, n) —— gen 用 list[1] */
        case BI_ASSERT:  *lo = *hi = 1; break;
        case BI_TRAP:    *lo = *hi = 0; break;
        case BI_LEN:     *lo = *hi = 1; break;
        case BI_PTR_ADD: *lo = *hi = 2; break;   /* gen 用 list[0..1] */
        case BI_MEMCPY:  *lo = *hi = 3; break;   /* gen 用 list[0..2] */
        case BI_SVC:     *lo = 1; *hi = 7; break;/* sys_raw(nr, a1..a6) */
        case BI_CALL_IMPORT: *lo = 1; *hi = 9; break; /* 名字 + 最多 8 个参数 */
        case BI_HEAP_BASE: case BI_HEAP_SIZE: case BI_OS_KIND: case BI_OS_NAME:
        case BI_RAW_ARGC: case BI_RAW_ARGV: case BI_RAW_ENVP:
        case BI_LING_DEPS: case BI_LING_VERSION:
            *lo = *hi = 0; break;
        default: *lo = 0; *hi = -1; break;
    }
}

/* ------------------------------------------------------- 指令补充与工具 */
static void i_mov(int rd, int rm) { w32(0xAA0003E0u | (rm << 16) | rd); }

/* 数据项内的绝对地址重定位 */
typedef struct { int item; size_t off; int label; } DataReloc;
static DataReloc g_drel[2048]; static int g_ndrel;
static void data_reloc(int item, size_t off, int label) {
    if (g_silent) return;
    if (g_ndrel >= 2048) die("too many data relocations");
    g_drel[g_ndrel++] = (DataReloc){item, off, label};
}
static int intern_str(const char *bytes, int len) {
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg == SEG_RO && it->size == len &&
            !memcmp(it->bytes.d, bytes, len)) return it->label;
    }
    int idx = item_new(SEG_RO, 8);
    Item *it = &g_item[idx];
    buf_u64(&it->bytes, (u64)len);
    buf_bytes(&it->bytes, bytes, len);
    buf_u8(&it->bytes, 0);           /* str 附带 NUL：WrenOS 的 SYS_WRITE 直接可用 */
    it->size = (int)it->bytes.len;   /* 头部 8 字节 + 正文 + NUL 都要占位 */
    return it->label;                /* 返回标签，不是 item 下标！ */
}

/* "文件:行" —— 运行期报错（越界/除零/空指针）带上它，才知道是源码哪一行。
   用静态缓冲，调用方立刻 intern 成只读数据，不会被后续调用覆盖。 */
static char g_where_buf[1100];
static const char *where_str(int line) {
    const char *f = g_diag_file ? g_diag_file : (O.srcfile ? O.srcfile : "?");
    snprintf(g_where_buf, sizeof g_where_buf, "%s:%d", f, line);
    return g_where_buf;
}
static int memcpy_label = -1;
static int heap_label = -1;
static int argc_label, argv_label, envp_label, deps_label;
#ifndef LING_VERSION_STR
#define LING_VERSION_STR "0.0.0-dev"   /* 构建时用 -DLING_VERSION_STR=\"$(cat VERSION)\" 覆盖 */
#endif
static char g_deps_text[4096]; static size_t g_deps_len;
static int heap_item = -1;
static void ensure_memcpy(void) {
    if (memcpy_label >= 0) return;
    memcpy_label = label_new();
    lbl_text(memcpy_label);
    /* __memcpy(x0=dst, x1=src, x2=n) —— 编译器自带的支持例程 */
    int Lword = label_new(), Ltail = label_new(), Lbyte = label_new(), Ldone = label_new();
    i_cmp_i(X2, 8); i_bcond(CC_LO, Ltail);
    lbl_text(Lword);
    i_ldr(X3, X1, 0); i_str(X3, X0, 0);
    i_add_i(X1, X1, 8); i_add_i(X0, X0, 8); i_sub_i(X2, X2, 8);
    i_cmp_i(X2, 8); i_bcond(CC_HS, Lword);
    lbl_text(Ltail);
    i_cbz(X2, Ldone, 0);
    lbl_text(Lbyte);
    i_ldrb(X3, X1, 0); i_strb(X3, X0, 0);
    i_add_i(X1, X1, 1); i_add_i(X0, X0, 1); i_sub_i(X2, X2, 1);
    i_cbnz(X2, Lbyte);
    lbl_text(Ldone);
    i_ret();
}
static void emit_copy(int dstreg, int srcreg, int size) {
    ensure_memcpy();
    movabs_imm(X10, (u64)size);
    i_mov(X2, X10);
    i_mov(X9, dstreg);            /* 允许 dst/src 与 x0/x1 重叠，先挪dst */
    i_mov(X0, srcreg);
    i_mov(X1, X9);
    i_bl(memcpy_label);
}

/* 带宽度感知地读写内存：rd 在 base+off 处取值 / 写 rt */
static void emit_load_w(int rd, int base, i64 off, Type *ty) {
    switch (ty->kind) {
        case TY_BYTE: case TY_BOOL:
            if (off >= 0 && off <= 4095) { i_ldrb(rd, base, (u32)off); return; }
            movabs_imm(X9, (u64)off); i_add_r(X9, base, X9); i_ldrb(rd, X9, 0); return;
        case TY_VOID: return;
        default:
            load_at(rd, base, off); return;
    }
}
static void emit_store_w(int rt, int base, i64 off, Type *ty) {
    switch (ty->kind) {
        case TY_BYTE: case TY_BOOL:
            if (off >= 0 && off <= 4095) { i_strb(rt, base, (u32)off); return; }
            movabs_imm(X9, (u64)off); i_add_r(X9, base, X9); i_strb(rt, X9, 0); return;
        case TY_VOID: return;
        default:
            store_at(rt, base, off); return;
    }
}
static void emit_frame_addr(int rd, i64 off) {   /* off 为负（相对 x29） */
    i64 pos = -off;
    if (pos <= 4088) { i_sub_i(rd, X29, (u32)pos); return; }
    movabs_imm(rd, (u64)pos); i_sub_r(rd, X29, rd);
}
static int call_runtime(const char *name, int nargs);
/* 分配失败别留空指针给程序去踩：报「要多少、池多大」再退。
   need 在调用 mem.alloc 之前就存进本函数的隐藏槽里，调用踩不坏它。 */
static void check_alloc_ok(int need_slot_off) {
    int ok = label_new();
    i_cmp_i(X0, 0); i_bcond(CC_NE, ok);
    load_at(X0, X29, need_slot_off);
    call_runtime("mem.omem", 1);
    lbl_text(ok);
}

/* 记一次引用。静默趟且有当前函数时记成「边」；
   其余情况（_start / __ling_init / 全局初值里取函数地址）一律当根，直接保活。 */
static void note_call(int fi) {
    if (fi < 0) return;
    g_func[fi].referenced = 1;
    if (!(g_silent && g_cur_fn >= 0)) { g_func[fi].live = 1; return; }
    if (g_nedges >= 16384) { g_func[fi].live = 1; return; }   /* 表满就退化成保活，不误删 */
    for (int i = 0; i < g_nedges; i++)
        if (g_edges[i].from == g_cur_fn && g_edges[i].to == fi) return;
    g_edges[g_nedges++] = (CEdge){ g_cur_fn, fi };
}

static int call_runtime(const char *name, int nargs) {
    int fi = func_find(name);
    if (fi >= 0) note_call(fi);   /* 编译器自己调进来的运行时函数必须保留 */
    if (fi < 0) die("内部需要运行时函数 '%s'，请确认 rt/ 库完整（自动 import 失效？）", name);
    if (g_func[fi].ty->npars != nargs)
        die("运行时函数 '%s' 参数数不符 (%d != %d)", name, g_func[fi].ty->npars, nargs);
    i_bl(g_func[fi].label);
    return fi;
}

static void gen_expr(Node *e);
static void gen_call(Node *e);
static int  fold_num(Node *e, u64 *out);
static int  builtin_id(const char *name);
static int is_aggregate(Type *t) { return t && (t->kind == TY_ARR || t->kind == TY_STRUCT); }

/* 发一次系统调用。各目标的差异只在这里收敛：
   WrenOS  -> svc #imm16，imm 就是调用号，参数 x0..x2
   Linux   -> x8 = 调用号，svc #0，参数 x0..x5
   FreeBSD -> 同 Linux 的形状，号表不同
   Darwin  -> x16 = 调用号，svc #0x80，且「进位=出错」需要翻回负数 errno */
static void emit_svc(u64 nr, int fix_errno) {
    switch (TG->abi) {
        case ABIR_WREN:
            i_svc((u32)nr);
            break;
        case ABIR_DARWIN:
            movabs_imm(X16, nr);
            i_svc(0x80);
            if (fix_errno) {
                i_mov(X9, X0);
                i_neg(X9, X9);
                i_csel(X0, X0, X9, CC_LO);    /* 进位为 0 -> 原值；为 1 -> -errno */
            }
            break;
        default:                              /* Linux / FreeBSD */
            movabs_imm(X8, nr);
            i_svc(0);
            break;
    }
}
static int tgt_wrenos(void) { return TG->abi == ABIR_WREN; }
/* errno 修正只在 Darwin 需要，见 emit_svc */

/* ---------------------------------------------- 左值地址：结果在 x0 */
static void emit_addr_of_lvalue(Node *e) {
    switch (e->kind) {
        case X_ID: {
            int li = local_find(e->name);
            if (li >= 0) { emit_frame_addr(X0, g_local[li].off); return; }
            int gi = glob_find(e->name);
            if (gi >= 0) { i_movabs_patchable(X0, g_glob[gi].label); return; }
            int fi = func_find(e->name);
            if (fi >= 0) { i_movabs_patchable(X0, g_func[fi].label); return; }
            die("翎:%d: 未定义的标识符 '%s'", e->line, e->name);
            return;
        }
        case X_FIELD: {
            gen_expr(e->a);                       /* x0 = 结构体/切片的地址或指针 */
            Type *bt = e->a->ty;
            if (bt && bt->kind == TY_PTR) bt = bt->elem;
            if (!bt) die("翎:%d: 无法求字段地址", e->line);
            if (bt->kind == TY_STR || bt->kind == TY_SLICE) {
                if (!strcmp(e->name, "len")) { i_ldr(X0, X0, 0); return; }
                if (bt->kind == TY_SLICE && !strcmp(e->name, "cap")) { i_ldr(X0, X0, 8); return; }
                if (!strcmp(e->name, "data")) { i_add_i(X0, X0, 16); return; }
                die("翎:%d: str/切片 只有 len%s 字段", e->line, 
                    bt->kind == TY_SLICE ? "/cap/data" : "");
            }
            if (bt->kind != TY_STRUCT) die("翎:%d: '%s' 不是结构体/切片", e->line, type_name(bt));
            int off = 0; Type *fty = NULL;
            if (!struct_field(bt->sd, e->name, &off, &fty))
                die("翎:%d: 结构体 %s 没有字段 '%s'", e->line, bt->sd->name, e->name);
            if (off) i_add_i(X0, X0, (u32)off);
            e->ty = fty;
            return;
        }
        case X_INDEX: {
            /* 语义：容器表达式先求值，再求下标；元素地址 = 数据指针 + idx*elem_size。
               切片/字符串的值是「头指针」：[0]=len, [8]=cap(切片), [16..]=元素。 */
            Type *bt = e->a->ty;
            if (!bt) die("翎:%d: 不能对未知类型取下标", e->line);
            Type *elem; int chk = O.bounds_check;
            if      (bt->kind == TY_PTR)   { elem = index_elem(bt); chk = 0; }
            else if (bt->kind == TY_ARR)   { elem = bt->elem; }
            else if (bt->kind == TY_SLICE) { elem = bt->elem; }
            else if (bt->kind == TY_STR)   { elem = &T_BYTE; }
            else die("翎:%d: 不能对 %s 取下标", e->line, type_name(bt));
            int esz = elem_size(elem);

            gen_expr(e->a);  i_push(X0);          /* [sp+16]=容器 */
            gen_expr(e->b);  i_push(X0);          /* [sp]=下标 */
            g_edept += 2;

            i_ldr(X1, XSP, 16);                   /* X1 = 容器（切片/串是头指针） */
            /* 指针下标：写路径的容器也要判 null（读路径判了，写路径以前没判）。
               此时下标还在栈上（下面 2423 会重新装进 X0），所以这里可以放心占用 X0。 */
            if (bt->kind == TY_PTR && O.nil_check) {
                int nok = label_new();
                i_cmp_i(X1, 0); i_bcond(CC_NE, nok);
                { const char *w = where_str(e->line);
                  i_movabs_patchable(X0, intern_str(w, (int)strlen(w))); }
                call_runtime("mem.nul_at", 1);              /* 不返回 */
                lbl_text(nok);
            }
            if      (bt->kind == TY_SLICE || bt->kind == TY_STR) {
                i_ldr(X2, X1, 0);                                  /* X2 = len */
                i_add_i(X1, X1, bt->kind == TY_SLICE ? 16 : 8);    /* X1 = 数据区 */
            } else if (bt->kind == TY_ARR) {
                movabs_imm(X2, (u64)bt->n);
            } else { i_mov(X2, XZR); }
            i_ldr(X0, XSP, 0);                    /* X0 = 下标 */
            if (chk) {
                int ok = label_new(), fail = label_new();
                i_cmp_i(X0, 0); i_bcond(CC_LT, fail);
                i_cmp_r(X2, X0); i_bcond(CC_LE, fail);          /* len <= idx */
                i_b(ok);
                lbl_text(fail);
                i_mov(X1, X2);                                  /* x1 = len */
                /* x0 还是下标；把「文件:行」放进 x2，凑成 (i, n, where) 三个参数。
                   不能用别的寄存器中转：movabs 是几条指令，得先确认它只写 rd。 */
                { const char *w = where_str(e->line);
                  i_movabs_patchable(X2, intern_str(w, (int)strlen(w))); }
                call_runtime("mem.oob_at", 3);                  /* 不返回 */
                lbl_text(ok);
            }
            if (esz > 1) {
                if ((esz & (esz - 1)) == 0) {
                    int sh = 0; while ((1 << sh) < esz) sh++;
                    i_lsl(X0, X0, sh);
                } else { movabs_imm(X9, (u64)esz); i_mul(X0, X0, X9); }
            }
            i_add_r(X0, X1, X0);                                 /* 元素地址 */
            i_add_i(XSP, XSP, 32); g_edept -= 2;                 /* 弹掉容器与下标 */
            e->ty = elem;
            return;
        }
        default:
            die("翎:%d: 这不是一个可取地址的左值", e->line);
    }
}


/* ==========================================================================
 * 6.5 类型检查（只推类型与报错，不出代码）
 * ==========================================================================*/

static int type_assignable(Type *want, Type *got) {
    if (!want || !got) return 0;
    if (type_eq(want, got)) return 1;
    if (want->kind == TY_VOID) return 0;
    if (type_is_intlike(want) && type_is_intlike(got)) return 1;
    if (want->kind == TY_PTR && got->kind == TY_PTR)
        return want->elem->kind == TY_VOID || got->elem->kind == TY_VOID;
    if (want->kind == TY_PTR && got->kind == TY_ARR && type_eq(want->elem, got->elem)) return 1;
    if (want->kind == TY_SLICE && got->kind == TY_SLICE) return 1;
    return 0;
}
static int type_is_lvalue(Node *e) {
    return e->kind == X_ID || e->kind == X_INDEX || e->kind == X_FIELD ||
           (e->kind == X_UN && e->num == TK_STAR);
}
static StructDef *node_struct(Node *e) {
    Type *t = e->ty;
    if (!t) return NULL;
    if (t->kind == TY_STRUCT) return t->sd;
    if (t->kind == TY_PTR && t->elem->kind == TY_STRUCT) return t->elem->sd;
    return NULL;
}
static int glob_find_name(const char *exact) {
    for (int i = 0; i < g_nglob; i++) if (!strcmp(g_glob[i].name, exact)) return i;
    return -1;
}
/* 模块限定的成员名：x.y -> "x.y"（x 是模块时用于直接查登记名） */
static char *qualified_of(Node *e) {
    static char buf[256];
    if (e->kind == X_FIELD && e->a->kind == X_ID)
        snprintf(buf, sizeof buf, "%s.%s", e->a->name, e->name);
    else snprintf(buf, sizeof buf, "%s", e->name ? e->name : "");
    return buf;
}
/* 点号路径：textkit.csv.fields -> "textkit.csv.fields"（递归拼） */
static char *qualified_name(Node *callee) {
    if (callee->kind == X_ID) return callee->name;
    if (callee->kind == X_FIELD) {
        char *head = qualified_name(callee->a);
        if (!head) return NULL;
        /* 必须返回独立缓冲：用同一个 static 缓冲区时，深层递归会把 head 自己覆盖掉 */
        char *buf = xmalloc(512);
        snprintf(buf, 512, "%s.%s", head, callee->name);
        return buf;
    }
    return NULL;
}

static Type *tc_expr(Node *e);
static char *candidate_list(Node *callee, int n);
static Type *index_elem(Type *c) {   /* *void 当下标容器时按字节看 */
    Type *e = c->elem;
    return (e && e->kind == TY_VOID) ? &T_BYTE : e;
}
static int is_aggregate(Type *t);
static int mod_find(const char *name);
static char *qualified_of(Node *e);
static int glob_find_name(const char *exact);

/* 找一个匹配实参类型的重载；返回下标或 -1（未找到），错误时直接 die */
/* 名字匹配优先级：
   3 = 完全限定名相等（"mem.alloc"）或「本模块.短名」——模块内部裸调用自己；
   1 = 只有短名相同（跨模块兜底，多个同名时不鼓励，靠限定名消歧）。*/
static int name_score(const char *fname, const char *q) {
    if (!strcmp(fname, q)) return 3;
    char buf[512];
    snprintf(buf, sizeof buf, "%s.%s", g_curmod, q);
    if (!strcmp(fname, buf)) return 3;
    const char *dot = strrchr(fname, '.');
    if (dot && !strcmp(dot + 1, q)) return 1;
    return 0;
}

static int resolve_call(Node *call, Type **at, int n, int strict) {
    (void)strict;
    char *nm = qualified_name(call->a);
    if (!nm) return -1;
    int best_score = 0, exact = -1, loose = -1, ncand = 0;
    for (int i = 0; i < g_nfunc; i++) {
        Func *f = &g_func[i];
        int sc = name_score(f->name, nm);
        if (!sc) continue;
        if (f->ty->npars != n) continue;
        if (sc < best_score) continue;              /* 只保留优先级最高的一档 */
        if (sc > best_score) { best_score = sc; exact = loose = -1; ncand = 0; }
        ncand++;
        int allexact = 1, allcompat = 1;
        for (int k = 0; k < n; k++) {
            if (!type_eq(f->ty->pars[k], at[k])) allexact = 0;
            if (!type_assignable(f->ty->pars[k], at[k])) allcompat = 0;
        }
        if (allexact && exact < 0) exact = i;
        if (allcompat && loose < 0) loose = i;
    }
    if (exact >= 0) return exact;
    if (loose >= 0) return loose;
    return -1;
}

static char *candidate_list(Node *callee, int n) {
    static char buf[1024];
    int p = 0;
    char *nm = qualified_name(callee);
    for (int i = 0; i < g_nfunc && p < 900; i++) {
        Func *f = &g_func[i];
        int match = 0;
        if (nm) {
            if (!strcmp(f->name, nm)) match = 1;
            const char *dot = strrchr(f->name, '.');
            if (dot && !strcmp(dot + 1, nm)) match = 1;
            if (dot && nm && !strcmp(f->name, nm)) match = 1;
        }
        if (!match) continue;
        p += snprintf(buf + p, sizeof buf - p, "%s%s(", p ? " | " : "", f->name);
        for (int k = 0; k < f->ty->npars; k++)
            p += snprintf(buf + p, sizeof buf - p, "%s%s", k ? "," : "", type_name(f->ty->pars[k]));
        p += snprintf(buf + p, sizeof buf - p, ")");
    }
    if (!p) snprintf(buf, sizeof buf, "（无同名函数）");
    return buf;
}

/* UFCS：x.f(a…) —— f 不是字段时，去接收者类型的「家」模块找 f(x, a…) */
static int ufcs_resolve(Node *recv, const char *fname, Type **at, int n, Type **rett) {
    const char *home = type_home(recv->ty);
    if (!home) return -1;
    char q[300];
    snprintf(q, sizeof q, "%s.%s", home, fname);
    for (int i = 0; i < g_nfunc; i++) {
        Func *f = &g_func[i];
        if (strcmp(f->name, q) || f->ty->npars != n + 1) continue;
        if (!type_assignable(f->ty->pars[0], at[0])) continue;
        int ok = 1;
        for (int k = 0; k < n; k++)
            if (!type_assignable(f->ty->pars[k + 1], at[k + 1])) { ok = 0; break; }
        if (!ok) continue;
        *rett = f->ty->ret ? f->ty->ret : &T_VOID;
        return i;
    }
    return -1;
}

static int is_struct_field(Node *base, const char *fname) {
    Type *t = base->ty;
    if (!t) return 0;
    if (t->kind == TY_PTR) t = t->elem;
    if (t && t->kind == TY_STRUCT)
        for (int i = 0; i < t->sd->nfield; i++)
            if (!strcmp(t->sd->f[i].name, fname)) return 1;
    return 0;
}

static Type *tc_call(Node *e) {
    Node *callee = e->a;
    int n = e->nlist;
    if (callee->kind == X_ID) {
        int bid = builtin_id(callee->name);
        if (bid) {
            /* 先卡元数：代码生成按下标读实参，少给一个就是越界读 AST。 */
            { int lo = 0, hi = 0;
              builtin_arity(bid, &lo, &hi);
              if (n < lo || (hi >= 0 && n > hi)) {
                  if (lo == hi)
                      die("翎:%d: %s 需要 %d 个实参，实际给了 %d 个",
                          (int)e->line, callee->name, lo, n);
                  else if (hi < 0)
                      die("翎:%d: %s 至少需要 %d 个实参，实际给了 %d 个",
                          (int)e->line, callee->name, lo, n);
                  else
                      die("翎:%d: %s 需要 %d..%d 个实参，实际给了 %d 个",
                          (int)e->line, callee->name, lo, hi, n);
              } }
            for (int i = 0; i < n; i++)
                if (e->list[i]->kind != X_TYPEARG) tc_expr(e->list[i]);
            switch (bid) {
                case BI_SIZEOF:
                    if (n != 1 || e->list[0]->kind != X_TYPEARG)
                        die("翎:%d: sizeof 需要一个类型实参", e->line);
                    return &T_INT;
                case BI_CAST:
                    if (n != 2 || e->list[0]->kind != X_TYPEARG)
                        die("翎:%d: cast(类型, 值) 需要两个实参", e->line);
                    return e->list[0]->ty;
                case BI_ALLOC: case BI_SLICE:
                    if (n < 1 || n > 2 || e->list[0]->kind != X_TYPEARG)
                        die("翎:%d: %s(T) / %s(T, n) 的第一实参必须是类型",
                            e->line, callee->name, callee->name);
                    if (bid == BI_ALLOC && n == 2) return type_ptr(e->list[0]->ty);
                    if (bid == BI_ALLOC) return type_ptr(e->list[0]->ty);
                    return type_slice(e->list[0]->ty);
                case BI_ADDR_OF:
                    if (n != 1) die("翎:%d: addr_of 需要一个实参", e->line);
                    if (!type_is_lvalue(e->list[0])) die("翎:%d: addr_of 需要左值", e->line);
                    return type_ptr(e->list[0]->ty);
                case BI_LEN:
                    if (n != 1) die("翎:%d: len 需要一个实参", e->line);
                    switch (e->list[0]->ty ? e->list[0]->ty->kind : -1) {
                        case TY_ARR: case TY_SLICE: case TY_STR: return &T_INT;
                        default: die("翎:%d: len 不适用于 %s", e->line, 
                                     type_name(e->list[0]->ty));
                    }
                case BI_PTR_ADD:  return e->list[0]->ty;
                case BI_MEMCPY:   return &T_INT;
                case BI_CALL_IMPORT:
                    if (TG->container != CONT_PE)
                        die("翎:%d: call_import 只在 windows 目标下可用（当前 %s）",
                            (int)e->line, TG->name);
                    if (n < 1 || e->list[0]->kind != X_STR)
                        die("翎:%d: call_import 的第一个实参必须是导入名字符串", (int)e->line);
                    if (n - 1 > 8) die("翎:%d: call_import 最多 8 个参数", (int)e->line);
                    return &T_INT;
                case BI_SVC:      return &T_INT;
                case BI_HEAP_BASE:return type_ptr(&T_BYTE);
                case BI_HEAP_SIZE:return &T_INT;
                case BI_OS_KIND:  return &T_INT;
                case BI_OS_NAME:  return &T_STR;
                case BI_RAW_ARGC: return &T_INT;
                case BI_RAW_ARGV: case BI_RAW_ENVP: return type_ptr(&T_VOID);
                case BI_LING_DEPS: case BI_LING_VERSION: return &T_STR;
                case BI_ASSERT: case BI_TRAP: return &T_VOID;
            }
            return &T_INT;
        }
    }
    /* 变量名遮蔽函数名：局部/全局里存着指针 -> 这是间接调用 */
    int callee_is_var = callee->kind == X_ID &&
                        (local_find(callee->name) >= 0 || glob_find(callee->name) >= 0);
    if ((callee->kind != X_ID && callee->kind != X_FIELD) || callee_is_var) {
        tc_expr(callee);
        for (int i = 0; i < n; i++) tc_expr(e->list[i]);
        if (!type_is_ptrish(callee->ty))
            die("翎:%d: 只能调用函数或 fnptr，实际是 %s", e->line, type_name(callee->ty));
        e->fn = -2;                                  /* 间接调用 */
        return &T_INT;
    }
    /* x.f(...) —— UFCS：基不是模块名、也不是结构体字段时，
       按接收者类型的归属模块找 f(x, a…) */
    if (callee->kind == X_FIELD &&
        !(callee->a->kind == X_ID && mod_find(callee->a->name) >= 0) &&
        !is_struct_field(callee->a, callee->name)) {
        tc_expr(callee->a);
        if (callee->a->ty != &T_MODULE && type_home(callee->a->ty)) {
            Type *uat[65];
            if (n + 1 > 65) die("翎:%d: 实参过多", (int)e->line);
            uat[0] = callee->a->ty;
            for (int i = 0; i < n; i++) {
                if (e->list[i]->kind == X_TYPEARG)
                    die("翎:%d: UFCS 调用不接受类型实参", (int)e->line);
                uat[i + 1] = tc_expr(e->list[i]);
            }
            Type *rt = NULL;
            int fi = ufcs_resolve(callee->a, callee->name, uat, n, &rt);
            if (fi < 0)
                die("翎:%d: 类型 %s 的归属模块 '%s' 里没有匹配的方法 %s（%d 个实参）",
                    (int)e->line, type_name(callee->a->ty), type_home(callee->a->ty),
                    callee->name, n);
            note_call(fi);
            e->fn = fi; e->flag = 7;
            return rt;
        }
    }
    Type *at[64];
    if (n > 64) die("翎:%d: 实参过多", e->line);
    for (int i = 0; i < n; i++) {
        if (e->list[i]->kind == X_TYPEARG)
            die("翎:%d: 只有内建函数接受类型实参", e->line);
        at[i] = tc_expr(e->list[i]);
        if (!at[i]) die("翎:%d: 实参 %d 类型未知", e->line, i + 1);
    }
    int fi = resolve_call(e, at, n, 0);
    if (fi < 0) {
        char have[512]; int hp = 0;
        for (int i = 0; i < n; i++)
            hp += snprintf(have + hp, sizeof have - hp, "%s%s", i ? ", " : "", type_name(at[i]));
        die("翎:%d: 没有匹配的重载 '%s(%s)'。同名候选：%s",
            e->line, qualified_name(callee), have, candidate_list(callee, n));
    }
    Func *f = &g_func[fi];
    note_call(fi);
    e->fn = fi;
    for (int i = 0; i < n; i++)
        if (!type_assignable(f->ty->pars[i], at[i]))
            die("翎:%d: 实参 %d：%s 不能传给 %s（需要 cast）",
                e->line, i + 1, type_name(at[i]), type_name(f->ty->pars[i]));
    return f->ty->ret ? f->ty->ret : &T_VOID;
}

static Type *tc_expr(Node *e) {
    if (e->tyc) return e->ty;
    e->tyc = 1;
    switch (e->kind) {
        case X_NUM: if (!e->ty) e->ty = &T_INT; return e->ty;
        case X_STR: return e->ty = &T_STR;
        case X_NIL: return e->ty = type_ptr(&T_VOID);
        case X_TYPEARG: return e->ty = NULL;
        case X_ID: {
            int li = local_find(e->name);
            if (li >= 0) return e->ty = g_local[li].ty;
            int gi = glob_find(e->name);
            if (gi >= 0) return e->ty = g_glob[gi].ty;
            int fi = func_find(e->name);
            if (fi >= 0) { note_call(fi);                     /* 函数名当值 = 取地址 */
                           return e->ty = type_ptr(&T_VOID); }
            if (mod_find(e->name) >= 0) return e->ty = &T_MODULE;
            die(undef_hint(e->name), e->line, e->name);
            return NULL;
        }
        case X_INDEX: {
            tc_expr(e->a); tc_expr(e->b);
            Type *t = e->a->ty;
            if (!t) die("翎:%d: 下标容器类型未知", e->line);
            if (t->kind == TY_STR) return e->ty = &T_BYTE;
            if (t->kind == TY_PTR)  return e->ty = index_elem(t);
            if (t->kind == TY_ARR || t->kind == TY_SLICE) return e->ty = t->elem;
            die("翎:%d: 不能对 %s 取下标", e->line, type_name(t));
            return NULL;
        }
        case X_FIELD: {
            tc_expr(e->a);
            Type *t = e->a->ty;
            if (t == &T_MODULE) {                   /* mod.name —— 模块成员（或子模块） */
                char q[512];
                const char *qn = qualified_name(e->a);
                snprintf(q, sizeof q, "%s.%s", qn ? qn : e->a->name, e->name);
                if (mod_find(q) >= 0) {              /* 子模块：textkit.csv 这种 */
                    e->flag = 5;
                    return e->ty = &T_MODULE;
                }
                for (int i = 0; i < g_nfunc; i++)
                    if (!strcmp(g_func[i].name, q)) {
                        note_call(i);                  /* 模块函数值 = 取地址 */
                        e->flag = 2; e->fn = i;
                        return e->ty = type_ptr(&T_VOID);
                    }
                for (int i = 0; i < g_nglob; i++)
                    if (!strcmp(g_glob[i].name, q)) {
                        e->flag = 3;                 /* 模块里的全局变量 */
                        return e->ty = g_glob[i].ty;
                    }
                die("翎:%d: 模块 %s 里没有 '%s'", e->line, e->a->name, e->name);
            }
            if (!t) die("翎:%d: 字段访问的基类型未知", e->line);
            if (t->kind == TY_STR) {
                if (!strcmp(e->name, "len")) { e->flag = 1; return e->ty = &T_INT; }
                if (!strcmp(e->name, "data")) { e->flag = 1; return e->ty = type_ptr(&T_BYTE); }
                die("翎:%d: str 只有 .len 与 .data", e->line);
            }
            if (t->kind == TY_SLICE) {
                if (!strcmp(e->name, "len") || !strcmp(e->name, "cap")) {
                    e->flag = 1; return e->ty = &T_INT;
                }
                if (!strcmp(e->name, "data")) { e->flag = 1; return e->ty = type_ptr(t->elem); }
                die("翎:%d: 切片只有 .len/.cap/.data", e->line);
            }
            StructDef *sd = node_struct(e->a);
            if (!sd) die("翎:%d: '%s' 不是结构体/切片（是 %s）", e->line, 
                         e->name, type_name(t));
            for (int i = 0; i < sd->nfield; i++)
                if (!strcmp(sd->f[i].name, e->name)) return e->ty = sd->f[i].ty;
            die("翎:%d: 结构体 %s 没有字段 '%s'", e->line, sd->name, e->name);
            return NULL;
        }
        case X_UN: {
            tc_expr(e->a);
            Type *t = e->a->ty;
            switch ((int)e->num) {
                case TK_MINUS: case TK_TILDE:
                    if (!type_is_intlike(t)) die("翎:%d: 一元运算需要整数，实际 %s", e->line, type_name(t));
                    return e->ty = (t->kind == TY_BOOL ? &T_INT : t);
                case TK_BANG:
                    if (!type_is_intlike(t) && !type_is_ptrish(t) && t->kind != TY_STR &&
                        t->kind != TY_SLICE)
                        die("翎:%d: ! 需要 bool/指针，实际 %s", e->line, type_name(t));
                    return e->ty = &T_BOOL;
                case TK_STAR:
                    if (!t || t->kind != TY_PTR) die("翎:%d: * 需要指针，实际 %s", e->line, type_name(t));
                    return e->ty = t->elem;
                case TK_AMP:
                    if (!type_is_lvalue(e->a)) die("翎:%d: & 需要左值", e->line);
                    return e->ty = type_ptr(t);
            }
            return e->ty = &T_INT;
        }
        case X_BIN: {
            int op = (int)e->num;
            if (op == TK_DOTDOT) die("翎:%d: .. 只能用在 for 范围里", e->line);
            if (e->a->kind != X_STR || e->b->kind != X_STR) { tc_expr(e->a); tc_expr(e->b); }
            else { tc_expr(e->a); tc_expr(e->b); }
            Type *ta = e->a->ty, *tb = e->b->ty;
            switch (op) {
                case TK_ANDAND: case TK_OROR:
                    if (ta->kind != TY_BOOL || tb->kind != TY_BOOL)
                        die("翎:%d: and/or 需要两侧都是 bool（这里不是）", e->line);
                    return e->ty = &T_BOOL;
                case TK_LT: case TK_GT: case TK_LE: case TK_GE: case TK_EQEQ: case TK_NEQ: {
                    if (op == TK_EQEQ || op == TK_NEQ) {
                        if (ta->kind == TY_STR && tb->kind == TY_STR) return e->ty = &T_BOOL;
                        if (type_is_intlike(ta) && type_is_intlike(tb)) return e->ty = &T_BOOL;
                        if (type_is_ptrish(ta) && type_is_ptrish(tb)) return e->ty = &T_BOOL;
                        if (type_is_ptrish(ta) && tb->kind == TY_PTR && tb->elem->kind == TY_VOID)
                            return e->ty = &T_BOOL;
                        die("翎:%d: 不能比较 %s 与 %s", e->line, type_name(ta), type_name(tb));
                    }
                    if (!type_is_intlike(ta) && !type_is_ptrish(ta))
                        die("翎:%d: 不能对 %s 做大小比较", e->line, type_name(ta));
                    if (!type_assignable(ta, tb) && !type_assignable(tb, ta))
                        die("翎:%d: 比较的两侧类型不同 (%s / %s)", e->line, 
                            type_name(ta), type_name(tb));
                    return e->ty = &T_BOOL;
                }
                case TK_PLUS:
                    if (ta->kind == TY_STR && tb->kind == TY_STR) return e->ty = &T_STR;
                    if (type_is_intlike(ta) && type_is_intlike(tb))
                        return e->ty = (ta->kind == TY_BYTE || tb->kind == TY_BYTE) ? &T_INT : ta;
                    if (type_is_ptrish(ta) && type_is_intlike(tb)) return e->ty = ta;
                    die("翎:%d: + 不能用于 %s 与 %s", e->line, type_name(ta), type_name(tb));
                case TK_MINUS:
                    if (type_is_ptrish(ta) && type_is_ptrish(tb)) return e->ty = &T_INT;
                    if (type_is_ptrish(ta) && type_is_intlike(tb)) return e->ty = ta;
                    if (type_is_intlike(ta) && type_is_intlike(tb)) return e->ty = &T_INT;
                    die("翎:%d: - 不能用于 %s 与 %s", e->line, type_name(ta), type_name(tb));
                case TK_STAR: case TK_SLASH: case TK_PERCENT:
                case TK_AMP: case TK_BAR: case TK_CARET: case TK_SHL: case TK_SHR:
                    if (!type_is_intlike(ta) || !type_is_intlike(tb))
                        die("翎:%d: 该运算需要整数/bool，实际是 %s 与 %s", e->line, 
                            type_name(ta), type_name(tb));
                    return e->ty = &T_INT;
            }
            return e->ty = &T_INT;
        }
        case X_ASSIGN: {
            if (!type_is_lvalue(e->a)) die("翎:%d: 赋值左边不是左值", e->line);
            if (e->a->kind == X_ID) {
                int gi = glob_find(e->a->name);
                if (gi >= 0 && g_glob[gi].is_const && !g_glob[gi].init)
                    die("翎:%d: '%s' 是 let 声明，不可赋值", e->line, e->a->name);
                int li = local_find(e->a->name);
                if (li >= 0 && g_local[li].islet)
                    die("翎:%d: '%s' 是 let 声明，不可赋值", e->line, e->a->name);
            }
            tc_expr(e->a);
            /* 只有切片/字符串的合成属性不可写；结构体自己的同名字段照常可写 */
            if (e->a->kind == X_FIELD && e->a->flag && e->a->flag != 3)
                die("翎:%d: '.%s' 不是可写位置", (int)e->line, e->a->name);
            tc_expr(e->a);
            Type *r = tc_expr(e->b);
            if (e->flag && e->flag != TK_EQ) {
                if (!type_is_intlike(e->a->ty))
                    die("翎:%d: 复合赋值只适用于整数", e->line);
            } else if (!type_assignable(e->a->ty, r)) {
                if (is_aggregate(e->a->ty) && is_aggregate(r) && type_eq(e->a->ty, r)) { /* 整体拷贝 ok */ }
                else die("翎:%d: 不能把 %s 赋给 %s（需要 cast）", e->line, 
                         type_name(r), type_name(e->a->ty));
            }
            return e->ty = e->a->ty;
        }
        case X_TERNARY: {
            tc_expr(e->a);
            if (e->a->ty->kind != TY_BOOL)
                die("翎:%d: 三元条件必须是 bool", e->line);
            Type *t1 = tc_expr(e->b), *t2 = tc_expr(e->c);
            if (!type_assignable(t1, t2) && !type_assignable(t2, t1))
                die("翎:%d: 三元两个分支类型不同 (%s / %s)", e->line, type_name(t1), type_name(t2));
            return e->ty = t1;
        }
        case X_NEW: {
            Type *et = NULL;
            for (int i = 0; i < e->nlist; i++) {
                Type *t = tc_expr(e->list[i]);
                if (!et) et = t;
                else if (!type_assignable(et, t))
                    die("翎:%d: 数组字面量元素类型不一致 (%s / %s)", e->line, 
                        type_name(et), type_name(t));
            }
            return e->ty = type_slice(et ? et : &T_INT);
        }
        case X_CALL: return e->ty = tc_call(e);
        case X_SIZEOF: return e->ty = &T_INT;
        default: die("翎:%d: 不能对它做类型检查", e->line);
    }
    return NULL;
}

/* ==========================================================================
 * 7. 代码生成
 * ==========================================================================*/

static void gen_expr(Node *e);
static void gen_stmt(Node *s);

/* 左值的存储地址 -> x0 */
static void gen_addr(Node *e) {
    if (!e->tyc) tc_expr(e);
    switch (e->kind) {
        case X_ID: {
            int li = local_find(e->name);
            if (li >= 0) {
                Local *l = &g_local[li];
                if (l->byref) { load_at(X0, X29, l->off); i_ldr(X0, X0, 0); return; }
                emit_frame_addr(X0, l->off);
                return;
            }
            int gi = glob_find(e->name);
            if (gi >= 0) { i_movabs_patchable(X0, g_glob[gi].label); return; }
            int fi = func_find(e->name);
            if (fi >= 0) { i_movabs_patchable(X0, g_func[fi].label); return; }
            die(undef_hint(e->name), e->line, e->name);
        }
        case X_UN:
            if (e->num == TK_STAR) {
                gen_expr(e->a);
                /* 写路径（`*p = v`）以前完全没有空指针检查：读路径有、写路径没有，
                   于是 p == null 时是"往 0 写入"，崩溃现场离出错点很远。
                   这里和读路径用同一套（mem.nul_at 报位置后退出）。 */
                if (O.nil_check) {
                    int ok = label_new();
                    i_cmp_i(X0, 0); i_bcond(CC_NE, ok);
                    { const char *w = where_str(e->line);
                      i_movabs_patchable(X0, intern_str(w, (int)strlen(w))); }
                    call_runtime("mem.nul_at", 1);          /* 不返回 */
                    lbl_text(ok);
                }
                return;
            }
            break;
        case X_FIELD: {
            if (e->flag) die("翎:%d: .%s 是只读属性，没有可写地址", e->line, e->name);
            gen_expr(e->a);                       /* 聚合值 = 地址；指针 = 指针 */
            Type *bt = e->a->ty;
            if (bt && bt->kind == TY_PTR) bt = bt->elem;
            if (!bt || bt->kind != TY_STRUCT) die("翎:%d: 字段访问需要结构体", e->line);
            for (int i = 0; i < bt->sd->nfield; i++)
                if (!strcmp(bt->sd->f[i].name, e->name)) {
                    if (bt->sd->f[i].off) i_add_i(X0, X0, (u32)bt->sd->f[i].off);
                    e->ty = bt->sd->f[i].ty;
                    return;
                }
            die("翎:%d: 结构体 %s 无字段 '%s'", e->line, bt->sd->name, e->name);
        }
        case X_INDEX: {
            emit_addr_of_lvalue(e);
            return;
        }
        default: break;
    }
    die("翎:%d: 这不是左值", e->line);
}

static void gen_call(Node *e) {
    Node *callee = e->a;
    int n = e->nlist;
    /* ---- 内建函数 ---- */
    if (callee->kind == X_ID && builtin_id(callee->name)) {
        int bid = builtin_id(callee->name);
        switch (bid) {
            case BI_SIZEOF: movabs_imm(X0, (u64)type_size(e->list[0]->ty)); return;
            case BI_OS_KIND: movabs_imm(X0, (u64)TGT_INDEX); return;
            case BI_OS_NAME: i_movabs_patchable(X0,
                    intern_str(TG->os_label, (int)strlen(TG->os_label))); return;
            case BI_RAW_ARGC: load_at(X0, X29, 0); TEXT.len -= 4;
                              i_movabs_patchable(X0, argc_label); i_ldr(X0, X0, 0); return;
            case BI_RAW_ARGV: i_movabs_patchable(X0, argv_label); i_ldr(X0, X0, 0); return;
            case BI_RAW_ENVP: i_movabs_patchable(X0, envp_label); i_ldr(X0, X0, 0); return;
            case BI_LING_DEPS: i_movabs_patchable(X0, deps_label); return;
            case BI_LING_VERSION: i_movabs_patchable(X0,
                    intern_str(LING_VERSION_STR, (int)strlen(LING_VERSION_STR))); return;
            case BI_HEAP_SIZE: movabs_imm(X0, (u64)O.heap_size); return;
            case BI_HEAP_BASE: i_movabs_patchable(X0, heap_label); return;
            case BI_TRAP: i_brk(0x300); return;
            case BI_ASSERT: {
                /* assert(c)：c 为 0 时调用运行时 fail(msg)（不返回） */
                int ok = label_new();
                char msg[300];
                snprintf(msg, sizeof msg, "断言失败 %s:%d",
                         g_diag_file ? g_diag_file : (O.srcfile ? O.srcfile : "?"), (int)e->line);
                gen_expr(e->list[0]);
                i_cbnz(X0, ok);
                i_movabs_patchable(X0, intern_str(msg, (int)strlen(msg)));
                call_runtime("io.fail", 1);
                lbl_text(ok);
                return;
            }
            case BI_CAST: {
                Type *to = e->list[0]->ty;
                gen_expr(e->list[1]);
                if (to->kind == TY_BYTE) { movabs_imm(X9, 0xFF); i_and_r(X0, X0, X9); }
                return;
            }
            case BI_LEN: {
                gen_expr(e->list[0]);
                Type *t = e->list[0]->ty;
                if (t->kind == TY_ARR) { movabs_imm(X1, (u64)t->n); i_mov(X0, X1); return; }
                i_ldr(X0, X0, 0); return;                  /* str/slice 的头一个字段 */
            }
            case BI_ADDR_OF: gen_addr(e->list[0]); return;
            case BI_PTR_ADD: {
                gen_expr(e->list[0]); i_push(X0);
                gen_expr(e->list[1]); i_pop(X1);
                int esz = elem_size(e->list[0]->ty->elem);
                if (esz > 1) { movabs_imm(X9, (u64)esz); i_mul(X0, X0, X9); }
                i_add_r(X0, X1, X0);
                return;
            }
            case BI_MEMCPY: {
                for (int i = 0; i < 3; i++) { gen_expr(e->list[i]); i_push(X0); }
                i_pop(X2); i_pop(X1); i_pop(X0);
                ensure_memcpy(); i_bl(memcpy_label);
                return;
            }
            case BI_ALLOC: {
                Type *t = e->list[0]->ty;
                if (n == 1) {
                    movabs_imm(X0, (u64)type_size(t));       /* 单个对象 */
                } else {
                    gen_expr(e->list[1]);                     /* 元素个数 */
                    movabs_imm(X1, (u64)elem_size(t));
                    i_mul(X0, X0, X1);
                }
                {
                    int si = new_local("#需", &T_INT);
                    store_at(X0, X29, g_local[si].off);
                    call_runtime("mem.alloc", 1);              /* 已清零 */
                    check_alloc_ok(g_local[si].off);
                }
                return;
            }
            case BI_SLICE: {
                /* 切片布局：[0]=len [8]=cap [16..]=元素。值本身是头指针。 */
                Type *t = e->list[0]->ty;
                gen_expr(e->list[1]); i_push(X0);            /* 保存 n */
                movabs_imm(X1, (u64)elem_size(t));
                i_mul(X0, X0, X1);
                i_add_i(X0, X0, 16);
                {
                    int si = new_local("#需", &T_INT);
                    store_at(X0, X29, g_local[si].off);
                    call_runtime("mem.alloc", 1);             /* x0 = 头 */
                    check_alloc_ok(g_local[si].off);
                }
                i_pop(X1);                                    /* x1 = n */
                i_str(X1, X0, 0);                             /* len = n */
                i_add_i(X1, X0, 16); i_str(X1, X0, 8);        /* cap = &data */
                return;
            }
            case BI_CALL_IMPORT: {
                const char *nm = e->list[0]->name;
                int ii = import_find_or_add(nm);
                if (!g_imp_made[ii]) {                 /* 每个导入项一个跳板 */
                    g_imp_made[ii] = 1;
                    lbl_text(g_imp[ii].label);
                    i_movabs_patchable(X17, g_imp[ii].iat_label);
                    i_ldr(X17, X17, 0);
                    w32(0xD61F0000u | (X17 << 5));     /* br x17 */
                }
                int na = n - 1;
                for (int i = 0; i < na; i++) { gen_expr(e->list[1 + i]); i_push(X0); }
                for (int i = na - 1; i >= 0; i--) i_pop(i);
                i_bl(g_imp[ii].label);
                return;
            }
            case BI_SVC: {
                u64 nr = 0;
                if (!fold_num(e->list[0], &nr))
                    die("翎:%d: sys_raw 的调用号必须是编译期常量（数字或 let 常量）", e->line);
                int na = n - 1;
                if (na > TG->max_sysargs)
                    die("翎:%d: %s 一次系统调用最多 %d 个参数（这里 %d 个）",
                        (int)e->line, TG->abi_name, TG->max_sysargs, na);
                for (int i = 0; i < na; i++) { gen_expr(e->list[1 + i]); i_push(X0); }
                for (int i = na - 1; i >= 0; i--) i_pop(i);
                emit_svc(nr, 1);
                return;
            }
            default: die("翎:%d: 内建函数未实现", e->line);
        }
    }
    /* ---- 间接调用（fnptr） ---- */
    if (e->fn == -2) {
        gen_expr(callee); i_push(X0);
        for (int i = 0; i < n; i++) { gen_expr(e->list[i]); i_push(X0); }
        for (int i = n - 1; i >= 0; i--) i_pop(i);
        i_pop(X9);
        i_blr(X9);
        return;
    }
    /* ---- 直接调用 / UFCS 调用 ---- */
    Func *f = &g_func[e->fn];
    if (e->flag == 7) { gen_expr(callee->a); i_push(X0); }     /* 接收者是第 0 个参数 */
    for (int i = 0; i < n; i++) { gen_expr(e->list[i]); i_push(X0); }
    for (int i = n + (e->flag == 7 ? 1 : 0) - 1; i >= 0; i--) i_pop(i);
    i_bl(f->label);
}

static int builtin_id(const char *name);

/* ------------------------------------------------------------- 语句生成 */

static int g_break_st[24], g_cont_st[24], g_nloop;


/* defer 的「小函数」就地生成在 defer 站点之后，正常执行流用一条 b 跳过去。
   只有这样语句里引用的局部变量才还在作用域表里（事后统一生成会丢作用域）。
   thunk 收到 x0 = 登记者的帧基址，放进 x29 后，body 里的 [x29-..] 就原位生效。 */
static void gen_defer_thunk(int th, Node *inner) {
    int skip = label_new();
    i_b(skip);
    lbl_text(th);
    i_stp_pre(29, 30, 31, -2);          /* 存下调用者的 x29 / lr */
    i_add_i(X29, X0, 0);                /* x29 = 登记者的帧基址 */
    gen_stmt(inner);
    i_movz(X0, 0, 0);
    i_ldp_post(29, 30, 31, 2);          /* sp 已回到保存对的位置，成对恢复 */
    i_ret();
    lbl_text(skip);
}

static int stmt_has_defer(Node *s);
static int block_has_defer(Node *b) {
    if (!b || b->kind != S_BLOCK) return 0;
    for (int i = 0; i < b->nlist; i++) if (stmt_has_defer(b->list[i])) return 1;
    return 0;
}
static int stmt_has_defer(Node *s) {
    if (!s) return 0;
    switch (s->kind) {
        case S_DEFER: return 1;
        case S_BLOCK: for (int i=0;i<s->nlist;i++) if (stmt_has_defer(s->list[i])) return 1; return 0;
        case S_IF: return stmt_has_defer(s->b) || stmt_has_defer(s->c);
        case S_WHILE: case S_FOR: return block_has_defer(s->list ? s->list[0] : NULL);
        default: return 0;
    }
}

static void zero_frame_slot(Local *l) {
    emit_frame_addr(X1, l->off);
    i_movz(X2, 0, 0);
    int n = l->size;
    for (int off = 0; off < n; off += 8) {
        if (l->ty->kind == TY_BYTE && n == 8) { i_strb(X2, X1, (u32)off); return; }
        i_str(X2, X1, (u32)off);
    }
}

static void gen_stmt(Node *s) {
    if (!s) return;
    switch (s->kind) {
        case S_BLOCK: {
            int save = g_nlocal;
            for (int i = 0; i < s->nlist; i++) gen_stmt(s->list[i]);
            g_nlocal = save;
            return;
        }
        case S_DECL: {
            Type *t = s->ty;
            if (!t) { tc_expr(s->a); t = s->a->ty; }
            if (!t) die("翎:%d: '%s' 无法推断类型", s->line, s->name);
            if (s->flag && is_aggregate(t)) {
                /* let 的聚合值：v1 规定 let 只能绑定标量（聚合是 var 的领域） */
            }
            int li = new_local_ex(s->name, t, 0);
            g_local[li].islet = s->flag;
            Local *l = &g_local[li];
            if (s->a && s->a->kind == X_NEW && is_aggregate(t)) {
                /* var a: [N]T = [e0,e1,...] —— 直接在栈槽里逐元素写 */
                if (s->a->nlist > t->n) die("翎:%d: 初始化元素多于数组长度", s->line);
                zero_frame_slot(l);
                int esz = elem_size(t->elem);
                for (int i = 0; i < s->a->nlist; i++) {
                    gen_expr(s->a->list[i]);            /* x0 = 元素值 */
                    emit_frame_addr(X2, l->off);        /* x2 = 数组首地址 */
                    emit_store_w(X0, X2, (i64)i * esz, s->a->list[i]->ty);
                }
                return;
            }
            if (s->a && is_aggregate(t) && !is_aggregate(s->a->ty))
                die("翎:%d: 不能用 %s 初始化聚合类型 %s", (int)s->line,
                    type_name(s->a->ty), type_name(t));
            if (s->a && is_aggregate(t)) {
                gen_expr(s->a);                       /* 源地址 */
                i_push(X0);
                emit_frame_addr(X2, l->off);
                i_mov(X1, X2);
                i_pop(X0);
                emit_copy(X1, X0, type_size(t));
                return;
            }
            if (s->a) {
                gen_expr(s->a);
                if (!type_assignable(t, s->a->ty))
                    die("翎:%d: 不能用 %s 初始化 %s:%s", s->line, 
                        type_name(s->a->ty), s->name, type_name(t));
                emit_store_w(X0, X29, l->off, t);
            } else {
                zero_frame_slot(l);
            }
            return;
        }
        case S_EXPR: gen_expr(s->a); return;
        case S_IF: {
            gen_expr(s->a);
            if (!s->a->ty || s->a->ty->kind != TY_BOOL)
                die("翎:%d: if 条件必须是 bool", s->line);
            if (!s->c) {
                int end = label_new();
                i_cbz(X0, end, 0);
                gen_stmt(s->b);
                lbl_text(end);
                return;
            }
            int els = label_new(), end = label_new();
            i_cbz(X0, els, 0);
            gen_stmt(s->b);
            i_b(end);
            lbl_text(els);
            gen_stmt(s->c);
            lbl_text(end);
            return;
        }
        case S_WHILE: {
            int top = label_new(), exit_ = label_new();
            lbl_text(top);
            gen_expr(s->a);
            if (!s->a->ty || s->a->ty->kind != TY_BOOL)
                die("翎:%d: while 条件必须是 bool（实际 %s / 节点类型 %d）",
                    (int)s->line, s->a->ty ? type_name(s->a->ty) : "null", s->a->kind);
            i_cbz(X0, exit_, 0);
            g_break_st[g_nloop] = exit_; g_cont_st[g_nloop] = top; g_nloop++;
            gen_stmt(s->b);
            g_nloop--;
            i_b(top);
            lbl_text(exit_);
            return;
        }
        case S_FOR: {
            /* for i in lo..hi [by k] { }  —— 上界只求值一次 */
            Node *body = s->list[0];
            int step = 1;
            if (s->c) {
                if (s->c->kind != X_NUM) die("翎:%d: 步长必须是整数字面量", s->line);
                step = (int)s->c->num;
                if (!step) die("翎:%d: 步长不能为 0", s->line);
            }
            gen_expr(s->a);
            if (!type_is_intlike(s->a->ty))
                die("翎:%d: 遍历范围必须是整数，起点是 %s", s->line, type_name(s->a->ty));
            int vi = new_local(s->name, &T_INT);
            emit_store_w(X0, X29, g_local[vi].off, &T_INT);
            gen_expr(s->b);
            /* 上界不是整数时，早先会把它当地址写进循环上限 → 生成一个跑不完的死循环
               （拿数组当上界能实测出来）。这里直接拦掉，并给出改法。 */
            if (!type_is_intlike(s->b->ty))
                die("翎:%d: 遍历的上界必须是整数，实际是 %s。\n"
                    "    想遍历数组/切片/字符串请写 `* i in 0..len(容器)`，循环体里取 容器[i]",
                    s->line, type_name(s->b->ty));
            int hi = new_local("#限", &T_INT);
            emit_store_w(X0, X29, g_local[hi].off, &T_INT);
            int top = label_new(), exit_ = label_new();
            lbl_text(top);
            load_at(X0, X29, g_local[vi].off);
            load_at(X1, X29, g_local[hi].off);
            i_cmp_r(X0, X1);
            i_bcond(step > 0 ? CC_GE : CC_LE, exit_);
            g_break_st[g_nloop] = exit_; g_cont_st[g_nloop] = label_new();
            g_nloop++;
            gen_stmt(body);
            g_nloop--;
            lbl_text(g_cont_st[g_nloop]);
            load_at(X0, X29, g_local[vi].off);
            {
                u32 mag = (u32)(step > 0 ? step : -step);
                if (mag <= 0xFFFu) {
                    if (step > 0) i_add_i(X0, X0, mag); else i_sub_i(X0, X0, mag);
                } else {                       /* 大步长借 X9 走寄存器形式 */
                    movabs_imm(X9, (u64)mag);
                    if (step > 0) i_add_r(X0, X0, X9); else i_sub_r(X0, X0, X9);
                }
            }
            emit_store_w(X0, X29, g_local[vi].off, &T_INT);
            i_b(top);
            lbl_text(exit_);
            return;
        }
        case S_RETURN: {
            if (g_nloop < 0) {}
            if (s->a) {
                gen_expr(s->a);
                Type *rt = g_curfn ? g_curfn->ty->ret : &T_INT;
                if (rt && rt->kind != TY_VOID && !type_assignable(rt, s->a->ty))
                    die("翎:%d: 返回值类型 %s 与函数声明的 %s 不符", s->line, 
                        type_name(s->a->ty), type_name(rt));
                int ri = local_find("#_ret");
                if (ri >= 0) store_at(X0, X29, g_local[ri].off);
            }
            i_b(g_ret_label);
            return;
        }
        case S_BREAK:
            if (!g_nloop) die("翎:%d: break 不在循环里", s->line);
            i_b(g_break_st[g_nloop - 1]); return;
        case S_CONT:
            if (!g_nloop) die("翎:%d: continue 不在循环里", s->line);
            i_b(g_cont_st[g_nloop - 1]); return;
        case S_DEFER: {
            Node *inner = s->a;
            if (inner->kind != S_EXPR && inner->kind != X_ASSIGN)
                die("翎:%d: v1 的 defer 只接受调用或赋值语句", s->line);
            if (!g_ret_label) die("翎:%d: defer 只能出现在函数体内", s->line);
            int th = label_new();
            i_movabs_patchable(X0, th);
            i_mov(X1, X29);
            call_runtime("mem.defer_push", 2);
            gen_defer_thunk(th, inner);
            return;
        }
        case X_ASSIGN: gen_expr(s); return;
        default: gen_expr(s); return;
    }
}

/* ------------------------------------------------------------- 函数生成 */

static void gen_func(Func *f) {
    if (f->generated || !f->body) return;
    f->generated = 1;
    g_nlocal = 0; g_frame = 0; g_edept = 0; g_nloop = 0;
    g_curfn = f;
    lbl_text(f->label);
    i_stp_pre(29, 30, 31, -2);            /* [sp,#-16]! 存 fp/lr */
    i_add_i(X29, XSP, 0);                 /* mov x29, sp */
    size_t fpos = TEXT.len;
    i_sub_i(XSP, XSP, 0);                 /* 帧大小，稍后回填 */
    fix_add(fpos, -1, FX_FRAME);

    /* 顺序要紧：先把 x0..x7 的入参落到栈上，再做任何会踩寄存器的调用；
       返回槽清零也不许借用参数寄存器（否则第三个入参会被擦掉）。 */
    int np = f->ty->npars;
    if (np > 8) die("翎:%d: 翎 v1 最多 8 个形参（'%s' 有 %d 个）", (int)f->line, f->name, np);
    for (int i2 = 0; i2 < np; i2++) {
        Type *pt = f->ty->pars[i2];
        int li = new_local_ex(f->pnames[i2], pt, is_aggregate(pt) ? 1 : 0);
        store_at(i2, X29, g_local[li].off);
    }
    int ri = new_local("#_ret", &T_INT);
    store_at(XZR, X29, g_local[ri].off);          /* Rt=xzr 即「写 0」 */
    g_ret_label = label_new();

    int hasd = stmt_has_defer(f->body);
    int di = -1;
    if (hasd) {
        call_runtime("mem.defer_base", 0);
        di = new_local("#_dbase", &T_INT);
        store_at(X0, X29, g_local[di].off);
    }
    gen_stmt(f->body);
    lbl_text(g_ret_label);
    if (hasd) {
        load_at(X0, X29, g_local[di].off);
        call_runtime("mem.defer_run", 1);
    }
    load_at(X0, X29, g_local[ri].off);
    i_add_i(XSP, X29, 0);                 /* mov sp, x29 */
    i_ldp_post(29, 30, 31, 2);
    i_ret();

    g_frame = (g_frame + 15) & ~15;
    if (g_frame > 4088) die("函数 '%s' 的栈帧 %d 字节，超出单条 sub 的立即数范围", f->name, g_frame);
    if (tgt_wrenos() && g_frame > 3200)
        fprintf(stderr, "lingc: 警告: '%s' 栈帧 %d 字节，WrenOS 用户栈只有 4096 字节\n",
                f->name, g_frame);
    for (int i = 0; i < g_nfix; i++)
        if (g_fix[i].pos == fpos && g_fix[i].kind == FX_FRAME) { g_fix[i].aux = g_frame; break; }
    g_curfn = NULL;
    if (O.verbose) fprintf(stderr, "  fn %-28s 帧 %4d 字节\n", f->name, g_frame);
}

/* --------------------------------------------------- 全局常量折叠与注册 */

/* 只认数字常量：X_NUM 或「初值为数字的全局 let」 */
static int fold_num(Node *e, u64 *out) {
    if (e->kind == X_NUM) { *out = (u64)e->num; return 1; }
    if (e->kind == X_ID) {
        int gi = glob_find(e->name);
        if (gi >= 0 && g_glob[gi].is_const) {
            Item *it = &g_item[g_glob[gi].item];
            if (it->seg == SEG_DATA && it->bytes.len >= 8) {
                u64 v = 0;
                for (int k = 0; k < 8; k++) v |= (u64)it->bytes.d[k] << (8 * k);
                *out = v;
                return 1;
            }
        }
    }
    return 0;
}
static int fold_const(Node *e, u64 *val, int *label) {
    if (!e->tyc) tc_expr(e);
    *label = -1; *val = 0;
    switch (e->kind) {
        case X_NUM: *val = (u64)e->num; return 1;
        case X_NIL: *val = 0; return 1;
        case X_STR: *label = intern_str(e->name, e->flag); return 1;
        case X_SIZEOF: *val = (u64)type_size(e->ty); return 1;
        case X_ID: {
            int gi = glob_find(e->name);
            if (gi >= 0) { *label = g_glob[gi].label; return 1; }
            int fi = func_find(e->name);
            if (fi >= 0) { *label = g_func[fi].label; note_call(fi); return 1; }
            int li = local_find(e->name);
            if (li < 0) { /* 常量 let 全局已在上面覆盖 */ }
            return 0;
        }
        case X_UN:
            if (e->num == TK_MINUS && fold_const(e->a, val, label) && *label < 0) {
                *val = (u64)(-(i64)*val); return 1;
            }
            return 0;
        case X_BIN: {
            u64 b = 0, av = 0; int la = -1, lb = -1, ok = 0;
            if (*label >= 0) return 0;
            if (!fold_const(e->a, &av, &la) || la >= 0) return 0;
            if (!fold_const(e->b, &b, &lb) || lb >= 0) return 0;
            switch ((int)e->num) {
                case TK_PLUS: *val = av + b; ok = 1; break;
                case TK_MINUS: *val = av - b; ok = 1; break;
                case TK_STAR: *val = av * b; ok = 1; break;
                case TK_SLASH: if (b) { *val = (u64)((i64)av / (i64)b); ok = 1; } break;
                case TK_PERCENT: if (b) { *val = (u64)((i64)av % (i64)b); ok = 1; } break;
                case TK_SHL: *val = av << b; ok = 1; break;
                case TK_SHR: *val = (u64)((i64)av >> b); ok = 1; break;
                case TK_AMP: *val = av & b; ok = 1; break;
                case TK_BAR: *val = av | b; ok = 1; break;
                case TK_CARET: *val = av ^ b; ok = 1; break;
            }
            return ok;
        }
        default: return 0;
    }
}

static int global_data_item(Global *g) {
    int align = 8;
    if (g->ty->kind == TY_ARR || g->ty->kind == TY_STRUCT) align = 8;
    int idx = item_new(SEG_DATA, align);
    Item *it = &g_item[idx];
    int sz = type_size(g->ty); if (sz < 8) sz = 8;
    sz = (sz + 7) / 8 * 8;
    for (int i = 0; i < sz; i++) buf_u8(&it->bytes, 0);
    it->size = sz;
    return idx;
}
/* 把常量初始化写进 .data；成功返回 1 */
static int emit_const_init(Global *g, Node *init) {
    Item *it = &g_item[g->item];
    if (is_aggregate(g->ty)) {
        if (init->kind != X_NEW) return 0;
        if (type_size(g->ty) < init->nlist * elem_size(g->ty->elem)) return 0;
        Type *et = g->ty->elem;
        int esz = elem_size(et);
        for (int i = 0; i < init->nlist; i++) {
            u64 v = 0; int lb = -1;
            tc_expr(init->list[i]);
            if (!fold_const(init->list[i], &v, &lb)) return 0;
            if (lb >= 0) data_reloc(g->item, (size_t)i * esz, lb);
            else {
                for (int k = 0; k < esz; k++)
                    it->bytes.d[i * esz + k] = (u8)(v >> (8 * k));
            }
        }
        return 1;
    }
    u64 v = 0; int lb = -1;
    if (!fold_const(init, &v, &lb)) return 0;
    if (lb >= 0) { data_reloc(g->item, 0, lb); return 1; }
    for (int k = 0; k < 8; k++) it->bytes.d[k] = (u8)(v >> (8 * k));
    return 1;
}

/* ==========================================================================
 * 8. 模块装载（import）
 * ==========================================================================*/

typedef struct { char *name; char *path; char *src; Node **decls; int nd; } Mod;
static Mod g_mod[64]; static int g_nmod;

/* 按路径找模块源码，供 die() 回显。找不到就返回 NULL（那就只报行号）。 */
static char *g_loading_src = NULL;      /* 正在装载的模块源码（还没登记进 g_mod 前） */
static const char *g_loading_path = NULL;
static const char *mod_src_for(const char *path) {
    if (!path) return NULL;
    if (g_loading_path && g_loading_src && !strcmp(g_loading_path, path)) return g_loading_src;
    for (int i = 0; i < g_nmod; i++)
        if (g_mod[i].path && !strcmp(g_mod[i].path, path)) return g_mod[i].src;
    return NULL;
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *p = xmalloc((size_t)n + 1);
    if (fread(p, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(p); return NULL; }
    p[n] = 0;
    fclose(f);
    if (len) *len = (size_t)n;
    return p;
}
static int mod_find(const char *name) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, name)) return i;
    return -1;
}
static const char *target_dir(void) { return TG->rt; }

/* ---------------------------------------------------------------- 包与搜索路径
 * 翎的「库」就是一个目录，不需要 registry、不需要 lockfile、不需要联网：
 *   <包名>/pkg.info     可选清单：name= / version= / summary=
 *   <包名>/<模块>.ling   模块本体；也可 <包名>/main.ling 作为包的主模块
 * 搜索顺序（前面的先赢）：
 *   -I 目录 → LINGPATH（冒号分隔）→ ./libs → $HOME/.ling/lib → rt/<系统> → rt/common → 源文件目录
 * 每条 import 都记下「源文件内容哈希 + 包版本」，链接期烘进产物：
 * 二进制自己就能回答「我是用哪些版本的哪些代码编出来的」（持久）。 */

#define MAXDIRS 16
static int search_dirs(char (*out)[1024], int max) {
    int n = 0;
    for (int i = 0; i < O.nimp && n < max; i++)
        snprintf(out[n++], 1024, "%s", O.imp[i]);
    const char *lp = getenv("LINGPATH");
    if (lp && *lp) {
        char buf[2048];
        snprintf(buf, sizeof buf, "%s", lp);
        char *sv = NULL;
#if defined(_WIN32)
        win_path_norm(buf);          /* Windows 上 PATH 风格里带 '\\'，先归一 */
        const char *sep = ";";
#else
        const char *sep = ":";
#endif
        for (char *t = LING_STRTOK_R(buf, sep, &sv); t && n < max;
             t = LING_STRTOK_R(NULL, sep, &sv))
            snprintf(out[n++], 1024, "%s", t);
    }
    if (n < max) snprintf(out[n++], 1024, "./libs");
    if (n < max) snprintf(out[n++], 1024, "./pkgs");
#if defined(_WIN32)
    const char *home = getenv("USERPROFILE");
    if (!home || !*home) home = getenv("HOME");
#else
    const char *home = getenv("HOME");
#endif
    if (home && *home && n < max) snprintf(out[n++], 1024, "%s/.ling/lib", home);
    if (n < max) snprintf(out[n++], 1024, "%s/%s", O.linghome, target_dir());
    if (n < max) snprintf(out[n++], 1024, "%s/common", O.linghome);
    if (n < max) {
        snprintf(out[n], 1024, "%s", O.srcfile ? O.srcfile : ".");
        char *sl = strrchr(out[n], '/');
        if (sl) *sl = 0; else snprintf(out[n], 1024, ".");
        n++;
    }
    return n;
}

/* 包清单：从模块所在目录往上找 pkg.info（最多到搜索根） */
static void pkg_info_for(const char *modpath, char *ver, size_t vsz) {
    /* 找不到 pkg.info 时：标准库目录记 stdlib，其余记 unversioned —— 不猜版本号 */
    snprintf(ver, vsz, "%s", strstr(modpath, "/rt/") ? "stdlib" : "unversioned");
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", modpath);
    char *sl = strrchr(dir, '/');
    if (!sl) return;
    *sl = 0;
    for (int up = 0; up < 3; up++) {
        char p[1200];
        snprintf(p, sizeof p, "%s/pkg.info", dir);
        FILE *f = fopen(p, "rb");
        if (f) {
            char line[256];
            while (fgets(line, sizeof line, f)) {
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = 0;
                char *k = line;
                while (*k == ' ' || *k == '\t') k++;
                { char *ke = eq; while (ke > k && (ke[-1]==' '||ke[-1]=='\t')) *--ke = 0; }
                char *v = eq + 1;
                while (*v == ' ' || *v == '\t') v++;
                char *e = v + strlen(v);
                while (e > v && (e[-1]=='\n'||e[-1]=='\r'||e[-1]==' ')) *--e = 0;
                if (!strcmp(k, "version")) { snprintf(ver, vsz, "%s", v); break; }
            }
            fclose(f);
            return;
        }
        sl = strrchr(dir, '/');
        if (!sl) break;
        *sl = 0;
    }
}

static int locate_module(const char *name, char *out, size_t outs) {
    char dirs[MAXDIRS][1024];
    int nd = search_dirs(dirs, MAXDIRS);
    char dotted[256];
    snprintf(dotted, sizeof dotted, "%s", name);
    for (char *q = dotted; *q; q++) if (*q == '.') *q = '/';        /* pkg.mod -> pkg/mod */
    for (int i = 0; i < nd; i++) {
        const char *cand[2];
        cand[0] = "";
        char sub[1024];
        snprintf(sub, sizeof sub, "%s/main.ling", dotted);
        cand[1] = sub;                                             /* 包的主模块 */
        char p[2600];
        for (int k = 0; k < 2; k++) {
            if (k == 0) snprintf(p, sizeof p, "%s/%s.ling", dirs[i], dotted);
            else snprintf(p, sizeof p, "%s/%s", dirs[i], cand[1]);
            FILE *f = fopen(p, "rb");
            if (f) { fclose(f); snprintf(out, outs, "%s", p); return 1; }
        }
    }
    return 0;
}

/* 模块来源指纹 */
typedef struct { char *name; char *path; char version[32]; u64 hash; } ModInfo;
static ModInfo g_minf[64]; static int g_nminf;
static u64 fnv1a(const char *p, size_t n) {
    u64 h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= (u8)p[i]; h *= 1099511628211ull; }
    return h;
}

static void mod_load(const char *name, const char *path, int is_root);

static void follow_imports(Mod *m) {
    for (int i = 0; i < m->nd; i++) {
        Node *d = m->decls[i];
        if (d->kind != D_IMPORT) continue;
        if (mod_find(d->name) >= 0) continue;
        char p[1400];
        if (!locate_module(d->name, p, sizeof p))
            die("%s: 找不到模块 '%s'（搜索路径：%s/<target>, %s/common, 源文件目录, -I）",
                m->path, d->name, O.linghome, O.linghome);
        mod_load(d->name, p, 0);
    }
}

static void mod_load(const char *name, const char *path, int is_root) {
    size_t len = 0;
    char *src = read_file(path, &len);
    if (!src) die("%s: %s", path, errno ? strerror(errno) : "读不到文件");
    g_loading_src = src; g_loading_path = path;   /* 解析期报错要回显这一行 */
    check_utf8(src, len, path);          /* 源头挡掉残缺 UTF-8：下游报错才不会是乱码 */
    Lexer lx; memset(&lx, 0, sizeof lx);
    lx.src = src; lx.len = len; lx.path = path; lx.line = 1;
    lex_run(&lx);
    /* 预登记本文件里所有具名类型：`type X = struct` 可以先用后写，
       省掉一整类「未知类型」的顺序错误（结构体之间也允许互相引用）。
       引线形式里类型写作 `: X`（行首冒号），同样在这里登记。 */
    int lead = lead_style(lx.tok, lx.ntok);
    for (int i = 0; i + 2 < lx.ntok; i++) {
        const char *tn = NULL;
        if (lx.tok[i].kind == TK_TYPE && lx.tok[i + 1].kind == TK_IDENT &&
            lx.tok[i + 2].kind == TK_EQ)
            tn = lx.tok[i + 1].text;
        else if (lead && lx.tok[i].bol && lx.tok[i].kind == TK_COLON &&
                 lx.tok[i + 1].kind == TK_IDENT)
            tn = lx.tok[i + 1].text;
        if (!tn) continue;
        if (struct_lookup(tn)) continue;
        StructDef *sd = xmalloc(sizeof(StructDef));
        memset(sd, 0, sizeof *sd);        /* 没清零的话 nfield/size 是垃圾，会被误判「重复定义」 */
        sd->name = xstrdup(tn);
        sd->mod = name;
        g_structs[g_nstructs++] = sd;
    }
    /* 先按 token 扫一遍 import 并装载被依赖模块：这样本文件里写 list.List
       这种限定类型名时，结构体已经登记过了（否则解析到一半就「未知类型」）。
       引线形式的 `> io` 必须在**解析之前**就装载，否则参数表里的
       `*bytes.Buf` 会当场报「未知类型」。 */
    for (int i = 0; i + 1 < lx.ntok; i++) {
        const char *dep = NULL;
        if (lx.tok[i].kind == TK_IMPORT && lx.tok[i + 1].kind == TK_STR)
            dep = lx.tok[i + 1].text;
        else if (lead && lx.tok[i].bol && lx.tok[i].kind == TK_GT &&
                 lx.tok[i + 1].kind == TK_IDENT)
            dep = lx.tok[i + 1].text;
        if (!dep) continue;
        if (!*dep) die("%s:%d: import 需要非空的模块名", path, lx.tok[i].line);
        if (mod_find(dep) >= 0) continue;
        char dp[1600];
        if (!locate_module(dep, dp, sizeof dp))
            die("%s: 找不到模块 '%s'", path, dep);
        mod_load(dep, dp, 0);
    }
    Parser ps; memset(&ps, 0, sizeof ps);
    ps.text = src; ps.path = path; ps.mod = name; ps.T = lx.tok; ps.NT = lx.ntok;
    /* 解析阶段的报错也要能回显源码：把「当前文件」指到这个模块。
       否则语法错会顶着上一个模块的名字报出来，还可能回显别人的源码。 */
    g_curmod = name; g_diag_file = path;
    Node **decls = NULL; int nd = 0;
    if (lead) lead_parse_file(&ps, &decls, &nd);
    else parse_file(&ps, &decls, &nd);
    if (g_nminf < 64) {
        ModInfo *mi = &g_minf[g_nminf++];
        mi->name = xstrdup(name);
        mi->path = xstrdup(path);
        pkg_info_for(path, mi->version, sizeof mi->version);
        if (is_root && !strcmp(mi->version, "unversioned")) snprintf(mi->version, sizeof mi->version, "%s", "app");
        mi->hash = fnv1a(src, len);
    }
    if (g_nmod >= 64) die("模块过多");
    g_mod[g_nmod].name = xstrdup(name);
    g_mod[g_nmod].path = xstrdup(path);
    g_mod[g_nmod].src = src;              /* 留着：报错要回显这一行，不能 free */
    g_mod[g_nmod].decls = decls;
    g_mod[g_nmod].nd = nd;
    int me = g_nmod++;
    follow_imports(&g_mod[me]);
}

/* ==========================================================================
 * 9. 登记（pass 1）与整体生成
 * ==========================================================================*/

typedef struct { Node *init; Global *g; } PendingInit;
static PendingInit g_pinit[512]; static int g_npinit;

static void reg_funcs_module(Mod *m, int mi) {
    g_curmod = m->name; g_diag_file = m->path;
    for (int i = 0; i < m->nd; i++) {
        Node *d = m->decls[i];
        if (d->kind == D_FN) {
            if (g_nfunc >= MAXFUNCS) die("函数过多");
            Func *f = &g_func[g_nfunc++];
            char qn[256];
            snprintf(qn, sizeof qn, "%s.%s", m->name, d->name);
            f->name = xstrdup(qn);
            f->ty = d->ty;
            f->label = label_new();
            lbl_name(f->label, xstrdup(qn));
            f->body = d->list[d->nlist - 1];
            f->pnames = xmalloc(sizeof(char*) * (d->flag ? d->flag : 1));
            for (int k = 0; k < d->flag; k++) f->pnames[k] = d->list[k]->name;
            f->mod = mi;
            f->line = d->line;
            f->label_owner_fn = 1;
        }
    }
}

static void reg_globals_module(Mod *m, int mi) {
    g_curmod = m->name; g_diag_file = m->path;
    for (int i = 0; i < m->nd; i++) {
        Node *d = m->decls[i];
        if (d->kind == D_GVAR) {
            if (g_nglob >= MAXGLOBALS) die("全局变量过多");
            Global *g = &g_glob[g_nglob++];
            char qn[256];
            snprintf(qn, sizeof qn, "%s.%s", m->name, d->name);
            g->name = xstrdup(qn);
            Type *t = d->ty;
            if (!t && d->a) {
                if (d->a->kind == X_NEW) {
                    tc_expr(d->a->list[0]);
                    t = type_slice(d->a->list[0]->ty);
                } else {
                    g_curmod = m->name;
                    t = tc_expr(d->a);          /* 标量初值可以直接推断类型 */
                    if (!t || t->kind == TY_VOID)
                        die("%s:%d: 全局变量 '%s' 需要类型标注", m->path, d->line, d->name);
                }
            }
            if (!t) die("%s:%d: 全局变量 '%s' 既无类型也无初值", m->path, d->line, d->name);
            g->ty = t;
            g->is_const = d->flag;
            g->init = d->a;
            g->label = label_new();
            if (d->a && is_aggregate(t) && d->a->kind == X_NEW) {
                /* 静态数组：需要 [N]T 标注才落到 .data */
                if (t->kind != TY_ARR) die("%s:%d: 数组字面量只能初始化 [N]T（切片请用 slice(T,n)）",
                                           m->path, d->line);
                g->item = global_data_item(g);
                if (!emit_const_init(g, d->a)) {
                    g_item[g->item].seg = SEG_BSS; g_item[g->item].size = type_size(t);
                    g_pinit[g_npinit++] = (PendingInit){ d->a, g };
                }
            } else if (d->a) {
                g->item = global_data_item(g);
                if (!emit_const_init(g, d->a)) {
                    g_item[g->item].seg = SEG_BSS; g_item[g->item].size = 8;
                    g_pinit[g_npinit++] = (PendingInit){ d->a, g };
                }
            } else {
                g->item = item_new(SEG_BSS, 8);
                g_item[g->item].size = type_size(t) < 8 ? 8 : type_size(t);
            }
            label_at(g_item[g->item].label, 0);         /* 预登记，布局时给绝对地址 */
            g->label = g_item[g->item].label;
        }
    }
}

static void gen_init_fn(int init_label) {
    if (g_npinit == 0) {   /* 仍需一个空函数：_start 无条件调用它 */
        lbl_text(init_label);
        i_stp_pre(29, 30, 31, -2); i_add_i(X29, XSP, 0);
        i_add_i(XSP, X29, 0); i_ldp_post(29, 30, 31, 2); i_ret();
        return;
    }
    lbl_text(init_label);
    g_nlocal = 0; g_frame = 0; g_edept = 0; g_nloop = 0; g_curfn = NULL;
    g_ret_label = 0;
    i_stp_pre(29, 30, 31, -2);
    i_add_i(X29, XSP, 0);
    size_t fpos = TEXT.len;
    i_sub_i(XSP, XSP, 0);
    fix_add(fpos, -1, FX_FRAME);
    for (int i = 0; i < g_npinit; i++) {
        g_curmod = strchr(g_pinit[i].g->name, '.') ? g_pinit[i].g->name : "main";
        {   /* 临时把 g_curmod 设成该符号的模块前缀 */
            static char mb[128];
            char *dot = strchr(g_pinit[i].g->name, '.');
            if (dot) { size_t n = (size_t)(dot - g_pinit[i].g->name);
                       if (n > 127) n = 127; memcpy(mb, g_pinit[i].g->name, n); mb[n] = 0;
                       g_curmod = mb; }
        }
        Node *init = g_pinit[i].init;
        Global *g = g_pinit[i].g;
        if (init->kind == X_NEW && is_aggregate(g->ty)) {
            i_movabs_patchable(X1, g->label);
            Type *et = g->ty->kind == TY_ARR ? g->ty->elem : &T_INT;
            int esz = elem_size(et);
            for (int k = 0; k < init->nlist; k++) {
                gen_expr(init->list[k]);
                store_at(X0, X1, (i64)k * esz);
            }
        } else {
            gen_expr(init);
            i_movabs_patchable(X1, g->label);
            store_at(X0, X1, 0);
        }
    }
    g_frame = (g_frame + 15) & ~15;
    for (int i = 0; i < g_nfix; i++)
        if (g_fix[i].pos == fpos && g_fix[i].kind == FX_FRAME) { g_fix[i].aux = g_frame; break; }
    i_add_i(XSP, X29, 0);
    i_ldp_post(29, 30, 31, 2);
    i_ret();
}

/* ==========================================================================
 * 10. 布局与 ELF64 写出
 * ==========================================================================*/

static struct {
    u64 text_va, ro_va, data_va;
    size_t text_sz, ro_sz, data_sz, bss_sz;
    u64 entry;
} L;

static u64 align_up(u64 v, u64 a) { return (v + a - 1) / a * a; }
static size_t target_page(void) { return TG->container == CONT_MACHO ? MACH_ALIGN : 0x1000; }
#define MACH_HDR_ROOM 0x400          /* mach 头 + 加载命令在段内占的位置 */

/* 把某一段的 item 依次排到 [start_va, ...)，登记各自地址，返回结束地址 */
static u64 place_items(int seg, u64 start_va) {
    u64 cur = start_va;
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != seg) continue;
        cur = align_up(cur, (u64)(it->align ? it->align : 8));
        g_label_addr[it->label] = cur;
        g_label_alive[it->label] = 1;
        cur += (u64)(it->size ? it->size : (int)it->bytes.len);
    }
    return cur;
}

static void layout(void) {
    u64 pg = (u64)target_page();
    L.text_va = O.base_va;
    if (TG->container == CONT_MACHO) L.text_va = align_up(O.base_va + MACH_HDR_ROOM, 16);
    else if (TG->container == CONT_PE) L.text_va = O.base_va + 0x1000;   /* 前 0x1000 放 PE 头 */
    L.text_sz = TEXT.len;
    L.ro_va   = align_up(L.text_va + L.text_sz, pg);
    u64 ro_end   = place_items(SEG_RO, L.ro_va);
    L.ro_sz   = (size_t)(align_up(ro_end, 8) - L.ro_va);
    L.data_va = align_up(L.ro_va + L.ro_sz, pg);
    u64 data_end = place_items(SEG_DATA, L.data_va);
    L.data_sz = (size_t)(align_up(data_end, 8) - L.data_va);
    u64 bss_end  = place_items(SEG_BSS, L.data_va + L.data_sz);
    L.bss_sz  = (size_t)(bss_end - L.data_va);
    for (int i = 0; i < g_nsub; i++) {
        Item *it = &g_item[g_sublbl[i].item];
        g_label_addr[g_sublbl[i].id] = g_label_addr[it->label] + g_sublbl[i].off;
        g_label_alive[g_sublbl[i].id] = 1;
    }
    for (int i = 0; i < g_nlbls; i++) {
        LblRef *r = &g_lbls[i];
        u64 a = 0;
        if (r->seg == SEG_TEXT) a = L.text_va + r->off;
        else if (r->seg == SEG_RO) a = L.ro_va + r->off;
        else continue;
        g_label_addr[r->id] = a;
        g_label_alive[r->id] = 1;
    }
    patch_all(L.text_va);
}

static void put_ehdr(Buf *o, u64 entry, int phnum) {
    /* ELF64 头，64 字节，字段宽度一个都不能错 */
    u8 id[16] = {0x7f,'E','L','F',2,1,1,0, 0,0,0,0,0,0,0,0};
    buf_bytes(o, id, 16);                       /* 0..15  e_ident */
    buf_u16(o, 2);                              /* 16     e_type = ET_EXEC */
    buf_u16(o, 183);                            /* 18     e_machine = EM_AARCH64 */
    buf_u32(o, 1);                              /* 20     e_version */
    buf_u64(o, entry);                          /* 24     e_entry */
    buf_u64(o, 64);                             /* 32     e_phoff */
    buf_u64(o, 0);                              /* 40     e_shoff（无节头表） */
    buf_u32(o, 0);                              /* 48     e_flags */
    buf_u16(o, 64);                             /* 52     e_ehsize */
    buf_u16(o, 56);                             /* 54     e_phentsize */
    buf_u16(o, (u16)phnum);                     /* 56     e_phnum */
    buf_u16(o, 64);                             /* 58     e_shentsize */
    buf_u16(o, 0);                              /* 60     e_shnum */
    buf_u16(o, 0);                              /* 62     e_shstrndx */
    if (o->len != 64) die("ELF 头长度错误：%zu", o->len);
}
static void put_phdr(Buf *o, u32 flags, u64 off, u64 va, u64 filesz, u64 memsz) {
    buf_u32(o, 1); buf_u32(o, flags); buf_u64(o, off); buf_u64(o, va); buf_u64(o, va);
    buf_u64(o, filesz); buf_u64(o, memsz); buf_u64(o, 0x1000);
}
static void pad_to(Buf *o, size_t n) { while (o->len < n) buf_u8(o, 0); }

static void write_elf_impl(const char *path) {
    int pack = TG->pack;                      /* WrenOS 装载器按字节搬运，可紧排 */
    size_t hdr = 64 + 3 * 56;
    u64 off_text = pack ? hdr : 0x1000;
    u64 off_ro   = pack ? off_text + L.text_sz : align_up(off_text + L.text_sz, 0x1000);
    u64 off_data = pack ? off_ro + L.ro_sz : align_up(off_ro + L.ro_sz, 0x1000);
    size_t total = off_data + L.data_sz;

    Buf out; memset(&out, 0, sizeof out);
    buf_need(&out, total + 64);
    put_ehdr(&out, L.entry, 3);
    put_phdr(&out, 5, off_text, L.text_va, L.text_sz, L.text_sz);            /* R+X */
    put_phdr(&out, 4, off_ro,   L.ro_va,   L.ro_sz,   L.ro_sz);              /* R   */
    put_phdr(&out, 6, off_data, L.data_va, L.data_sz, L.bss_sz);             /* R+W */
    pad_to(&out, off_text);
    buf_bytes(&out, TEXT.d, TEXT.len);
    pad_to(&out, off_ro);
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != SEG_RO) continue;
        pad_to(&out, (size_t)(off_ro + (g_label_addr[it->label] - L.ro_va)));
        buf_bytes(&out, it->bytes.d, it->bytes.len);
    }
    pad_to(&out, off_data);
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != SEG_DATA) continue;
        pad_to(&out, (size_t)(off_data + (g_label_addr[it->label] - L.data_va)));
        buf_bytes(&out, it->bytes.d, it->bytes.len);
    }
    /* 数据段内的绝对地址重定位 */
    for (int i = 0; i < g_ndrel; i++) {
        Item *it = &g_item[g_drel[i].item];
        u64 v = g_label_addr[g_drel[i].label];
        if (!g_label_alive[g_drel[i].label])
            die("数据重定位引用了未生成字节的目标 '%s' (label %d)"
                " —— 全局初值里的函数地址必须算作根",
                g_label_name[g_drel[i].label] ? g_label_name[g_drel[i].label] : "(未知)",
                g_drel[i].label);
        size_t at = (size_t)(off_data + (g_label_addr[it->label] - L.data_va)) + g_drel[i].off;
        for (int k = 0; k < 8; k++) out.d[at + k] = (u8)(v >> (8 * k));
    }
    if (out.len > total) die("内部错误：ELF 布局溢出");
    pad_to(&out, total);

    FILE *f = fopen(path, "wb");
    if (!f) die("无法写出 %s", path);
    fwrite(out.d, 1, out.len, f);
    fclose(f);
    chmod(path, 0755);              /* 直接可执行，省一次 chmod */

    size_t pages = (L.text_sz + 0xFFF) / 0x1000
                 + (L.ro_sz + 0xFFF) / 0x1000
                 + (L.bss_sz + 0xFFF) / 0x1000;
    printf("目标=%s(%s)  text=%zu rodata=%zu data+bss=%zu  文件=%zu 字节  映射=%zu 页\n",
           TG->name, "elf", L.text_sz, L.ro_sz, L.bss_sz, out.len, pages);
    if (TG->pages_max && pages > (size_t)TG->pages_max)
        die("映像占 %zu 页，超出 WrenOS 装载器的 64 页上限（kMaxImageFrames）；"
            "请减小 --heap 或拆小程序", pages);
    free(out.d);
}

/* ------------------------------------------------------------ Mach-O 64 位
 * macOS / iOS 的可执行容器。静态、固定装载地址、不挂任何 dylib：
 *   mach_header_64 | LC_SEGMENT_64(TEXT: __text/__rodata)
 *                    | LC_SEGMENT_64(DATA: __data/__bss)
 *                    | LC_UNIXTHREAD(arm64 线程状态：pc/sp/lr/fp)
 * 段内保证 (addr - offset) 为常数，符合 Mach-O 的对全等要求。
 * 代码签名：write_macho() 写出 LC_CODE_SIGNATURE（SuperBlob + CodeDirectory +
 * 每页 SHA-256），字段按 cs_blobs.h 的 u32/u8 **紧排** 摆，magic/版本/flags/
 * hashSize/hashType/pageSize 都与规范一致，页哈希与 CDHash 用自带 SHA-256 算出来
 * 并真正落盘，另有 __LINKEDIT 段承载签名。判据是 tools/macho_sign_check.py：
 * 它按规范逐字段回读，并用 Python 的 hashlib 独立重算页哈希与 CDHash。
 * **未在 Apple Silicon 真机验过** —— 结构合规不等于内核接受，这两件事要分开说。
 *
 * 顺带记两个曾经静默错的地方（都是这轮修的）：
 *   1) sha256_final 的补长算成 64-(left%64)，只有长度 %64==0 时才等于标准 SHA-256；
 *   2) 摘要输出又把 state[] 按 32 位小端重排了一遍，而 state[] 本来就是大端字节流
 *      → 每个 4 字节字被反序，摘要"看起来像"哈希、其实永远对不上。 */

static void put_cstr16(Buf *b, const char *s) {
    char tmp[16]; memset(tmp, 0, sizeof tmp);
    if (s) strncpy(tmp, s, 15);
    buf_bytes(b, tmp, 16);
}

/* ── 就地写一个 32 位小端值（写 Mach-O 时用来回填长度字段）────────── */
static void buf_u32_at(Buf *b, size_t off, u32 v) {
    b->d[off]     = (u8)(v & 0xFF);
    b->d[off + 1] = (u8)((v >> 8) & 0xFF);
    b->d[off + 2] = (u8)((v >> 16) & 0xFF);
    b->d[off + 3] = (u8)((v >> 24) & 0xFF);
}
static u32 get_u32_at(const Buf *b, size_t off) {
    return (u32)b->d[off] | ((u32)b->d[off+1] << 8)
         | ((u32)b->d[off+2] << 16) | ((u32)b->d[off+3] << 24);
}
/* 就地写 64 位小端 / 32 位、64 位大端：Mach-O 加载命令是前面小端、
   代码签名结构是后面大端，两种都要能"先占位、后回填"。 */
static void buf_u64_at(Buf *b, size_t off, u64 v) {
    for (int i = 0; i < 8; i++) b->d[off + i] = (u8)(v >> (8 * i));
}
static void buf_be32_at(Buf *b, size_t off, u32 v) {
    b->d[off]     = (u8)(v >> 24);
    b->d[off + 1] = (u8)(v >> 16);
    b->d[off + 2] = (u8)(v >> 8);
    b->d[off + 3] = (u8)(v);
}
static void buf_be64_at(Buf *b, size_t off, u64 v) {
    for (int i = 0; i < 8; i++) b->d[off + i] = (u8)(v >> (56 - 8 * i));
}
/* Mach-O 与代码签名结构一律大端，所以字段都走这个 */
static void put_be64(Buf *b, u64 v) {
    b->d[b->len++] = (u8)(v >> 56);
    b->d[b->len++] = (u8)(v >> 48);
    b->d[b->len++] = (u8)(v >> 40);
    b->d[b->len++] = (u8)(v >> 32);
    b->d[b->len++] = (u8)(v >> 24);
    b->d[b->len++] = (u8)(v >> 16);
    b->d[b->len++] = (u8)(v >> 8);
    b->d[b->len++] = (u8)(v);
}

/* ── SHA-256（ad-hoc 代码签名要用，编译器里没有第二条语言）─────────
   按 FIPS 180-4 的常量自己写，不依赖任何外部库。
   只实现「一次喂一块」的用法：先 init，再对每块 update，最后 final。 */
typedef struct { u64 len; u8 buf[64]; int left; u8 state[32]; } Sha256;

static void sha256_init(Sha256 *c) {
    static const u32 h0[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 8; i++) {
        c->state[i*4+0] = (u8)(h0[i] >> 24);
        c->state[i*4+1] = (u8)(h0[i] >> 16);
        c->state[i*4+2] = (u8)(h0[i] >> 8);
        c->state[i*4+3] = (u8)(h0[i]);
    }
}

static u32 rotr32(u32 x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(Sha256 *c, const u8 *blk) {
    static const u32 K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    u32 w[64], s[8];
    for (int i = 0; i < 8; i++)
        s[i] = ((u32)c->state[i*4] << 24) | ((u32)c->state[i*4+1] << 16)
             | ((u32)c->state[i*4+2] << 8) | (u32)c->state[i*4+3];
    for (int i = 0; i < 16; i++)
        w[i] = ((u32)blk[i*4] << 24) | ((u32)blk[i*4+1] << 16)
             | ((u32)blk[i*4+2] << 8) | (u32)blk[i*4+3];
    for (int i = 16; i < 64; i++) {
        u32 s0 = rotr32(w[i-15],7) ^ rotr32(w[i-15],18) ^ (w[i-15] >> 3);
        u32 s1 = rotr32(w[i-2],17) ^ rotr32(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    u32 a=s[0],b=s[1],cc=s[2],d=s[3],e=s[4],f=s[5],g=s[6],h=s[7];
    for (int i = 0; i < 64; i++) {
        u32 S1 = rotr32(e,6) ^ rotr32(e,11) ^ rotr32(e,25);
        u32 ch = (e & f) ^ (~e & g);
        u32 t1 = h + S1 + ch + K[i] + w[i];
        u32 S0 = rotr32(a,2) ^ rotr32(a,13) ^ rotr32(a,22);
        u32 mj = (a & b) ^ (a & cc) ^ (b & cc);
        u32 t2 = S0 + mj;
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    s[0]+=a; s[1]+=b; s[2]+=cc; s[3]+=d; s[4]+=e; s[5]+=f; s[6]+=g; s[7]+=h;
    for (int i = 0; i < 8; i++) {
        c->state[i*4+0] = (u8)(s[i] >> 24);
        c->state[i*4+1] = (u8)(s[i] >> 16);
        c->state[i*4+2] = (u8)(s[i] >> 8);
        c->state[i*4+3] = (u8)(s[i]);
    }
}

/* 对整个 [start,end) 的字节范围算 SHA-256，结果写进 out[32]。
   Mach-O 的 CDHash 和页哈希都是「直接对字节范围求摘要」，所以一个函数够。 */
static void sha256_update(Sha256 *c, const void *p, size_t n) {
    const u8 *src = (const u8 *)p;
    c->len += n;
    while (n > 0) {
        size_t take = 64 - c->left;
        if (take > n) take = n;
        memcpy(c->buf + c->left, src, take);
        c->left += (int)take; src += take; n -= take;
        if (c->left == 64) {
            c->left = 0;
            sha256_block(c, c->buf);
        }
    }
}

static void sha256_final(Sha256 *c, u8 out[32]) {
    u64 blen = c->len * 8;
    /* 补长：先补 0x80，再补零到「模 64 余 56」，最后 8 字节写比特长度。
       原来写成 64-(left%64)，只有 left==0 时才凑巧对；其余长度算出来的是
       另一个函数的值 —— 页哈希与 CDHash 会静默全错（签名看着"有"，但验不过）。 */
    u8 pad[128];
    memset(pad, 0, sizeof pad);
    pad[0] = 0x80;
    size_t padlen = ((c->left < 56) ? (size_t)(56 - c->left) : (size_t)(120 - c->left)) + 8;
    for (int i = 0; i < 8; i++)
        pad[padlen - 8 + i] = (u8)((blen >> (56 - i * 8)) & 0xFF);
    sha256_update(c, pad, padlen);
    if (c->left) sha256_block(c, c->buf);
    /* state[] 里已经是「大端字节流」（sha256_block 就是按 s[i]>>24 逐字节写的），
       所以直接拷出去。以前这里又按 32 位小端组装了一遍 → 每个 4 字节字被反序，
       算出来的摘要字节序是错的（和标准 SHA-256 的差别只在字节序上，很能骗人）。 */
    for (int i = 0; i < 32; i++) out[i] = c->state[i];
    memset(c, 0, sizeof *c);
}


static void sha256_range(const u8 *data, u64 start, u64 end, u8 out[32]) {
    (void)data;
    Sha256 c; sha256_init(&c);
    u64 p = start, off = 0;
    while (p < end) {
        u8 blk[64]; u64 take = end - p;
        if (take > 64) take = 64;
        for (u64 i = 0; i < take; i++) blk[i] = data[start + off + i];
        sha256_update(&c, blk, (size_t)take);
        p += take; off += take;
    }
    sha256_final(&c, out);
}

/* 算「文件里 [start,end) 这一页」的 SHA-256：整页 2^pgsz 字节，末尾没填满的补 0。
   原来写死 4096 字节缓冲 + `if (start > 4096) 就当全 0 页`，而 arm64 的 Mach-O
   页是 16 KiB —— 第 2 页起每个都算成"全零页"，页哈希必然对不上。 */
static void sha256_page(const u8 *data, u64 start, u64 end, int pgsz, u8 out[32]) {
    u64 page = (u64)1 << pgsz;
    u8 *buf = (u8 *)xmalloc((size_t)page);
    memset(buf, 0, (size_t)page);
    u64 n = end - start;
    if (n > page) n = page;
    if (n) memcpy(buf, data + start, (size_t)n);
    Sha256 c; sha256_init(&c); sha256_update(&c, buf, (size_t)page); sha256_final(&c, out);
    free(buf);
}
/* segment_command_64 + section_64[]。offs[i] == (u64)-1 表示 __bss（S_ZEROFILL）。 */
static void put_macho_segment(Buf *b, const char *segname, u64 vmaddr, u64 vmsize,
                              u64 fileoff, u64 filesize, u32 maxprot, u32 initprot,
                              int nsects, const char **names, const u64 *addrs,
                              const u64 *sizes, const u64 *offs) {
    buf_u32(b, LC_SEGMENT_64);
    buf_u32(b, 72 + (u32)nsects * 80);
    put_cstr16(b, segname);
    buf_u64(b, vmaddr); buf_u64(b, vmsize);
    buf_u64(b, fileoff); buf_u64(b, filesize);
    buf_u32(b, maxprot); buf_u32(b, initprot);
    buf_u32(b, (u32)nsects); buf_u32(b, 0);
    for (int i = 0; i < nsects; i++) {
        put_cstr16(b, names[i]);
        put_cstr16(b, segname);
        buf_u64(b, addrs[i]); buf_u64(b, sizes[i]);
        int zerofill = (offs[i] == (u64)-1);
        buf_u32(b, zerofill ? 0u : (u32)offs[i]);
        buf_u32(b, 0);                                  /* sectalign = 2^0，偏移自己已对齐 */
        buf_u32(b, 0); buf_u32(b, 0);                   /* reloff / nreloc */
        buf_u32(b, zerofill ? 1u : 0u);                 /* S_ZEROFILL */
        buf_u32(b, 0); buf_u32(b, 0); buf_u32(b, 0);    /* reserved1..3 */
        (void)initprot;
    }
}

static void write_macho(const char *path) {

    /* 映射规则：段内 addr 与 fileoff 一一对应，所以 __text 前面留出的
       MACH_HDR_ROOM 正好放 mach_header + 3 条加载命令。 */
    u64 pg = (u64)target_page();
    u64 seg_base = TG->base_va;
    u64 hdr_cmds = 32 + (72 + 2 * 80) + (72 + 2 * 80) + 72 + (8 + 8 + 272) + 16;
    u64 text_fo = L.text_va - seg_base;
    if (text_fo < hdr_cmds) die("Mach-O 预留头部不足：%llu < %zu", (unsigned long long)text_fo, hdr_cmds);
    u64 ro_fo   = L.ro_va - seg_base;
    u64 data_fo = L.data_va - seg_base;
    u64 text_vmsize = L.data_va - seg_base;
    u64 bss_vm = align_up(L.data_va + L.data_sz, 8);
    /* layout() 里 L.bss_sz 是「自 data_va 起 data+bss 的总内存占用」 */
    u64 data_vmsize = align_up((u64)L.bss_sz, pg);
    if (data_vmsize < (u64)L.data_sz) data_vmsize = align_up((u64)L.data_sz, pg);
    u64 bss_sz = (L.data_va + L.bss_sz) - bss_vm;

    Buf out; memset(&out, 0, sizeof out);
    buf_need(&out, (size_t)(data_fo + L.data_sz + 64));
    buf_u32(&out, MH_MAGIC_64); buf_u32(&out, CPU_TYPE_ARM64); buf_u32(&out, 0);
    buf_u32(&out, MH_EXECUTE); buf_u32(&out, 5); buf_u32(&out, (u32)(hdr_cmds - 32));
    buf_u32(&out, MH_TWOLEVEL); buf_u32(&out, 0);

    const char *tn[2] = { "__text", "__rodata" };
    u64 ta[2] = { L.text_va, L.ro_va };
    u64 tsz[2] = { L.text_sz, L.ro_sz };
    u64 tof[2] = { text_fo, ro_fo };
    u32 rx = VM_PROT_READ | VM_PROT_EXEC;
    put_macho_segment(&out, "__TEXT", seg_base, text_vmsize, 0, text_vmsize, rx, rx, 2, tn, ta, tsz, tof);
    const char *dn[2] = { "__data", "__bss" };
    u64 da[2] = { L.data_va, bss_vm };
    u64 ds[2] = { L.data_sz, bss_sz };
    u64 dof[2] = { data_fo, (u64)-1 };
    u32 rw = VM_PROT_READ | VM_PROT_WRITE;
    put_macho_segment(&out, "__DATA", L.data_va, data_vmsize, data_fo, L.data_sz,
                      rw, rw, 2, dn, da, ds, dof);

    /* __LINKEDIT：只装代码签名。codesign / AMFI 是从这一段找签名的，
       签名数据不落在任何段里就等于"文件尾巴上有堆没人认的字节"。
       现在还不知道签名多大，先写一条空命令占位，最后回填。 */
    size_t linkedit_cmd_off = out.len;
    put_macho_segment(&out, "__LINKEDIT", 0, 0, 0, 0, VM_PROT_READ, VM_PROT_READ,
                      0, NULL, NULL, NULL, NULL);

    /* LC_UNIXTHREAD：arm_thread_state64_t 是 34 个 8 字节寄存器 = 272 字节，
       而 count 字段按「32 位字」计数 → 68。寄存器顺序是 x[0..28]、fp(29)、lr(30)、
       sp(31)、pc(32)、cpsr(33)：入口必须写进 pc（下标 32），写下标 31 写进的是 sp。 */
    buf_u32(&out, LC_UNIXTHREAD); buf_u32(&out, 8 + 8 + 272);
    buf_u32(&out, ARM_THREAD_STATE64); buf_u32(&out, 68);
    for (int i = 0; i < 34; i++)
        buf_u64(&out, i == 32 ? L.entry : 0);

    /* LC_CODE_SIGNATURE：先占位，签名的位置和大小等代码写完之后才知道。 */
    size_t codesig_cmd_off = out.len;
    buf_u32(&out, LC_CODE_SIGNATURE); buf_u32(&out, 16);
    buf_u32(&out, 0); buf_u32(&out, 0);              /* dataoff / datasize 回填 */

    pad_to(&out, (size_t)text_fo);
    buf_bytes(&out, TEXT.d, TEXT.len);
    pad_to(&out, (size_t)ro_fo);
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != SEG_RO) continue;
        pad_to(&out, (size_t)(ro_fo + (g_label_addr[it->label] - L.ro_va)));
        buf_bytes(&out, it->bytes.d, it->bytes.len);
    }
    pad_to(&out, (size_t)data_fo);
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != SEG_DATA) continue;
        pad_to(&out, (size_t)(data_fo + (g_label_addr[it->label] - L.data_va)));
        buf_bytes(&out, it->bytes.d, it->bytes.len);
    }
    for (int i = 0; i < g_ndrel; i++) {
        Item *it = &g_item[g_drel[i].item];
        u64 v = g_label_addr[g_drel[i].label];
        size_t at = (size_t)(data_fo + (g_label_addr[it->label] - L.data_va)) + g_drel[i].off;
        for (int k = 0; k < 8 && at + k < out.len; k++)
            out.d[at + k] = (u8)(v >> (8 * k));
    }



    /* ── ad-hoc 代码签名（LC_CODE_SIGNATURE）─────────────────────────────
       Apple Silicon 的内核对每个 Mach-O 可执行文件都验签名；签名不对直接以
       "Code Signature Invalid" 拒载。ad-hoc 签名 = 自己当 issuer、没有证书链，
       结构严格按 Apple 的 `cs_blobs.h` 摆（**一律大端**）：

         SuperBlob{ magic=0xFADE0CC0, length, count=1,
                    index[0] = { type=CSSLOT_CODEDIRECTORY(0), offset=20 } }
         CodeDirectory{ magic=0xFADE0C02, length, version=0x20400,
                        flags=CS_ADHOC(0x2), hashOffset, identOffset,
                        nSpecialSlots=1, nCodeSlots, codeLimit,
                        hashSize=32, hashType=SHA256(2), platform, pageSize=log2(页),
                        spare2, scatterOffset, teamOffset, spare3,
                        codeLimit64, execSegBase, execSegLimit, execSegFlags }
         [ident 串][CDHash 槽(32 字节)][每页哈希 × nCodeSlots]

       六个以前踩过的坑，这里逐条钉住：
         · 字段是 u32/u8 **紧排**，不是每字段 8 字节（那样 magic 会落成别的数）；
         · SuperBlob 的魔数是 0xFADE0CC0，CodeDirectory 的是 0xFADE0C02，别串台；
         · pageSize 存的是 **log2**，arm64 是 16 KiB 页 → 14（不是 12，也不是字节数）；
         · 没有 SlotMapping 时槽是**线性**的：第 i 页就是第 i 个代码槽；
         · CDHash 在「特殊槽 -1」= hashOffset - hashSize 处，是 CodeDirectory
           自身（该槽置 0 时）的 SHA-256；
         · 页哈希只覆盖 [0, codeLimit)，签名区自己不进哈希。 */
    {
        u64 code_end = out.len;
        /* __LINKEDIT 的 fileoff 必须与该段的 vmaddr 模页同余（bin_check 会查），
           所以签名起点按整页对齐 —— 代价是文件尾部最多多一页 0，换来段映射自洽。 */
        u64 sig_off  = align_up(code_end, pg);          /* __LINKEDIT 起点 */
        int pgsz_log = 0;
        { u64 v = pg; while (v > 1) { v >>= 1; pgsz_log++; } }   /* 16 KiB → 14 */
        const char *ident = "__ling";                   /* ad-hoc 也要有标识串 */
        u64 ident_len = (u64)strlen(ident) + 1;         /* 含结尾 NUL */
        u64 ident_off = 88;                             /* version 0x20400 的头部长度 */
        u64 special   = align_up(ident_off + ident_len, 16);
        u64 hash_off  = special + 32;                   /* 1 个特殊槽 = CDHash */
        u64 code_limit = sig_off;
        u64 ncode     = (code_limit + pg - 1) / pg;     /* 页数向上取整 */
        u64 cd_len    = hash_off + ncode * 32;
        u64 datasize  = 20 + cd_len;                    /* SuperBlob 12 + 索引 8 + CD */

        pad_to(&out, (size_t)sig_off);                  /* code_end 到 sig_off 之间补 0 */
        buf_need(&out, (size_t)datasize);
        memset(out.d + out.len, 0, (size_t)datasize);
        out.len += (size_t)datasize;

        size_t sb  = (size_t)sig_off;                   /* SuperBlob 起点 */
        size_t cdo = sb + 20;                           /* CodeDirectory 起点 */
        buf_be32_at(&out, sb + 0,  0xFADE0CC0u);        /* CSMAGIC_EMBEDDED_SIGNATURE */
        buf_be32_at(&out, sb + 4,  (u32)datasize);
        buf_be32_at(&out, sb + 8,  1u);                 /* count */
        buf_be32_at(&out, sb + 12, 0u);                 /* index[0].type = CODEDIRECTORY */
        buf_be32_at(&out, sb + 16, 20u);                /* index[0].offset */
        memcpy(out.d + cdo + ident_off, ident, (size_t)ident_len);

        buf_be32_at(&out, cdo +  0, 0xFADE0C02u);       /* CSMAGIC_CODEDIRECTORY */
        buf_be32_at(&out, cdo +  4, (u32)cd_len);
        buf_be32_at(&out, cdo +  8, 0x20400u);          /* version：带 execSeg* 字段 */
        buf_be32_at(&out, cdo + 12, 0x2u);              /* flags = CS_ADHOC */
        buf_be32_at(&out, cdo + 16, (u32)hash_off);
        buf_be32_at(&out, cdo + 20, (u32)ident_off);
        buf_be32_at(&out, cdo + 24, 1u);                /* nSpecialSlots */
        buf_be32_at(&out, cdo + 28, (u32)ncode);        /* nCodeSlots */
        buf_be32_at(&out, cdo + 32, (u32)code_limit);
        out.d[cdo + 36] = 32;                           /* hashSize = SHA-256 */
        out.d[cdo + 37] = 2;                            /* hashType = 2 (SHA256) */
        out.d[cdo + 38] = 0;                            /* platform */
        out.d[cdo + 39] = (u8)pgsz_log;                 /* pageSize = log2(页) */
        buf_be32_at(&out, cdo + 40, 0u);                /* spare2 */
        buf_be32_at(&out, cdo + 44, 0u);                /* scatterOffset（线性排布，不用） */
        buf_be32_at(&out, cdo + 48, 0u);                /* teamOffset */
        buf_be32_at(&out, cdo + 52, 0u);                /* spare3 */
        buf_be64_at(&out, cdo + 56, code_limit);        /* codeLimit64 */
        buf_be64_at(&out, cdo + 64, text_fo);           /* execSegBase */
        buf_be64_at(&out, cdo + 72, text_fo + L.text_sz); /* execSegLimit */
        buf_be64_at(&out, cdo + 80, 1ull);              /* CS_EXECSEG_MAIN_BINARY */

        /* 回填 __LINKEDIT 与 LC_CODE_SIGNATURE —— 第 0 页包含头部，
           页哈希必须是"最终字节"，所以回填要在算哈希之前。 */
        u64 linkedit_vm     = L.data_va + data_vmsize;
        u64 linkedit_vmsize = align_up(datasize, pg);
        buf_u64_at(&out, linkedit_cmd_off + 24, linkedit_vm);
        buf_u64_at(&out, linkedit_cmd_off + 32, linkedit_vmsize);
        buf_u64_at(&out, linkedit_cmd_off + 40, sig_off);
        buf_u64_at(&out, linkedit_cmd_off + 48, datasize);
        buf_u32_at(&out, codesig_cmd_off + 8,  (u32)sig_off);
        buf_u32_at(&out, codesig_cmd_off + 12, (u32)datasize);

        /* 每页 SHA-256 → 代码槽 i */
        for (u64 i = 0; i < ncode; i++) {
            u64 fs = i * pg;
            u64 fe = fs + pg;
            if (fe > code_limit) fe = code_limit;
            u8 ph[32];
            sha256_page(out.d, fs, fe, pgsz_log, ph);
            memcpy(out.d + cdo + (size_t)hash_off + (size_t)(i * 32), ph, 32);
        }
        /* CDHash = CodeDirectory 自身（此时 CDHash 槽仍是 0）的 SHA-256 */
        u8 dch[32];
        sha256_range(out.d, cdo, cdo + cd_len, dch);
        memcpy(out.d + cdo + (size_t)hash_off - 32, dch, 32);
    }

    FILE *f = fopen(path, "wb");
    if (!f) die("无法写出 %s", path);
    fwrite(out.d, 1, out.len, f);
    fclose(f);
    chmod(path, 0755);
    if (!getenv("LING_QUIET")) printf("目标=%s(macho)  __text=%llu __rodata=%llu __data=%llu __bss=%llu  文件=%zu 字节  入口=0x%llx\n",
           TG->os_label, (unsigned long long)L.text_sz, (unsigned long long)L.ro_sz,
           (unsigned long long)L.data_sz, (unsigned long long)bss_sz, out.len,
           (unsigned long long)L.entry);
    free(out.d);
}

/* ------------------------------------------------------------- PE / COFF
 * Windows ARM64（含 WoA）。两个关键点：
 *   1) 不用裸系统调用（号表随版本漂移），而是标准导入表：每个导入项生成
 *      一段跳板 `movabs x17 -> ldr x17 -> br x17`，落在 .text 里；
 *   2) 不开 DYNAMIC_BASE，所以不加基址重定位表，ImageBase 就是实际地址
 *      （翎生成的是固定地址映像，movabs 里烘的是绝对地址）。 */
#define PE_FILEALIGN   0x200u
#define PE_SECTALIGN   0x1000u
#define PE_HEADERSIZE  0x400u
#define IMAGE_FILE_MACHINE_ARM64  0xAA64u

static u64 idat_ilt, idat_iat, idat_names;

static void make_idata_item(void) {
    if (TG->container != CONT_PE) return;
    if (g_nimp == 0) return;
    u64 desc = 40;                          /* 一个描述符 + 一个终止项 */
    /* ILT 与 IAT 都必须以一项 0 结尾，所以各多留一个槽 */
    idat_ilt = desc;
    idat_iat = desc + ((u64)g_nimp + 1) * 8;
    idat_names = idat_iat + ((u64)g_nimp + 1) * 8;
    u64 off = idat_names;
    for (int i = 0; i < g_nimp; i++) {
        off += 2 + strlen(g_imp[i].name) + 1;
        off = (off + 1) & ~1ull;
    }
    off += 16;                      /* 还要放 "KERNEL32.dll" 本体 */
    idata_item = item_new(SEG_DATA, 8);
    Item *it = &g_item[idata_item];
    for (u64 k = 0; k < off; k++) buf_u8(&it->bytes, 0);
    it->size = (int)off;
    for (int i = 0; i < g_nimp; i++)
        lbl_in_item(g_imp[i].iat_label, idata_item, idat_iat + (u64)i * 8);
}

static void put_sec_hdr(Buf *o, const char *name, u64 vsize, u64 va_rva, u64 rawsz,
                        u64 rawoff, u32 chars) {
    char nm[8]; memset(nm, 0, 8); strncpy(nm, name, 7);
    buf_bytes(o, nm, 8);
    buf_u32(o, (u32)vsize); buf_u32(o, (u32)va_rva);
    buf_u32(o, (u32)rawsz); buf_u32(o, (u32)rawoff);
    buf_u32(o, 0); buf_u32(o, 0);                 /* 重定位/行号指针 */
    buf_u16(o, 0); buf_u16(o, 0);                 /* 数 */
    buf_u32(o, chars);
}

static void write_pe(const char *path) {
    u64 ib = TG->base_va;
    u64 text_rva = L.text_va - ib, ro_rva = L.ro_va - ib, data_rva = L.data_va - ib;
    u64 raw_text = PE_HEADERSIZE;
    u64 raw_ro   = align_up(raw_text + L.text_sz, PE_FILEALIGN);
    u64 raw_data = align_up(raw_ro + L.ro_sz, PE_FILEALIGN);
    u64 data_raw_sz = align_up(L.data_sz, PE_FILEALIGN);
    u64 size_of_image = align_up(data_rva + (u64)L.bss_sz, PE_SECTALIGN);
    u64 idata_va = idata_item >= 0 ? g_label_addr[g_item[idata_item].label] : 0;

    /* 先把导入表内容填进 idata 项（此时各项地址已知） */
    if (idata_item >= 0) {
        Item *it = &g_item[idata_item];
        u64 idata_rva = idata_va - ib;                 /* 导入区在 .data 里的实际落点 */
        u64 ilt_rva = idata_rva + idat_ilt, iat_rva = idata_rva + idat_iat;
        u64 names = idata_rva + idat_names;
        u64 noff = idat_names;
        /* 描述符：OriginalFirstThunk / Name / FirstThunk */
        u32 *d = (u32 *)it->bytes.d;
        d[0] = (u32)ilt_rva;                        /* OriginalFirstThunk */
        d[4] = (u32)iat_rva;                        /* FirstThunk（IAT，加载器回填处） */
        (void)names; (void)noff;
        u64 w = idat_names;
        for (int i = 0; i < g_nimp; i++) {
            u64 hintname = idata_rva + w;
            u64 *ilt = (u64 *)(it->bytes.d + idat_ilt);
            ilt[i] = hintname;
            u64 *iat = (u64 *)(it->bytes.d + idat_iat);
            iat[i] = hintname;
            it->bytes.d[w] = 0; it->bytes.d[w + 1] = 0;         /* hint */
            strcpy((char *)it->bytes.d + w + 2, g_imp[i].name);
            w += 2 + strlen(g_imp[i].name) + 1;
            w = (w + 1) & ~1ull;
        }
        /* DLL 名字表：紧接在描述符之后不行——放在名字区末尾 */
        u64 dlln = w;
        strcpy((char *)it->bytes.d + dlln, "KERNEL32.dll");
        d[3] = (u32)(idata_rva + dlln);                 /* Name：DLL 名字 RVA */
    }

    Buf out; memset(&out, 0, sizeof out);
    buf_need(&out, (size_t)(raw_data + data_raw_sz + 64));
    /* DOS 头 */
    buf_u16(&out, 0x5A4D);                       /* 'MZ' */
    pad_to(&out, 0x3C);                          /* 其余 DOS 字段留空 */
    buf_u32(&out, 64);                           /* e_lfanew */
    if (out.len != 64) die("DOS 头长度错 %zu", out.len);
    buf_u32(&out, 0x00004550);                   /* "PE\0\0" */
    buf_u16(&out, IMAGE_FILE_MACHINE_ARM64);
    buf_u16(&out, 3);                            /* NumberOfSections */
    buf_u32(&out, 0); buf_u32(&out, 0); buf_u32(&out, 0);
    buf_u16(&out, 240);                          /* SizeOfOptionalHeader */
    buf_u16(&out, 0x0022);              /* Characteristics: EXECUTABLE | LARGE_ADDRESS_AWARE。
   以前这里多写了 0x2000（IMAGE_FILE_DLL）—— .exe 被标成 DLL，
   加载器按 DLL 语义处理，真机起不来。0x2022 就是这条 bug 的指纹。 */
    /* 可选头 PE32+ */
    buf_u16(&out, 0x020B); buf_u8(&out, 14); buf_u8(&out, 0);
    buf_u32(&out, (u32)align_up(L.text_sz, PE_FILEALIGN));
    buf_u32(&out, (u32)(align_up(L.ro_sz, PE_FILEALIGN) + data_raw_sz));
    buf_u32(&out, (u32)(L.bss_sz - L.data_sz));
    buf_u32(&out, (u32)text_rva);                /* AddressOfEntryPoint = _start */
    buf_u32(&out, (u32)text_rva);                /* BaseOfCode */
    buf_u64(&out, ib);
    buf_u32(&out, PE_SECTALIGN); buf_u32(&out, PE_FILEALIGN);
    buf_u16(&out, 6); buf_u16(&out, 0);          /* OS 版本 */
    buf_u16(&out, 0); buf_u16(&out, 0);          /* 镜像版本 */
    buf_u16(&out, 6); buf_u16(&out, 0);          /* 子系统版本 */
    buf_u32(&out, 0);
    buf_u32(&out, (u32)size_of_image);
    buf_u32(&out, PE_HEADERSIZE);
    buf_u32(&out, 0);                            /* 校验和 */
    buf_u16(&out, 3);                            /* IMAGE_SUBSYSTEM_WINDOWS_CUI */
    buf_u16(&out, 0);                            /* DllCharacteristics：不开 ASLR */
    buf_u64(&out, 0x100000); buf_u64(&out, 0x1000);
    buf_u64(&out, 0x100000); buf_u64(&out, 0x1000);
    buf_u32(&out, 0); buf_u32(&out, 16);
    for (int i = 0; i < 16; i++) {               /* 数据目录 */
        if (i == 1 && idata_item >= 0) { buf_u32(&out, (u32)(idata_va - ib)); buf_u32(&out, 40); }
        else { buf_u32(&out, 0); buf_u32(&out, 0); }
    }
    put_sec_hdr(&out, ".text",  L.text_sz, text_rva, align_up(L.text_sz, PE_FILEALIGN), raw_text, 0x60000020);
    put_sec_hdr(&out, ".rdata", L.ro_sz,   ro_rva,   align_up(L.ro_sz, PE_FILEALIGN),  raw_ro,   0x40000040);
    put_sec_hdr(&out, ".data",  L.bss_sz,  data_rva, data_raw_sz,                      raw_data, 0xC0000040);
    if (out.len > PE_HEADERSIZE)
        die("PE 头超出预留空间：%zu > %x（把 PE_HEADERSIZE 调大）", out.len, PE_HEADERSIZE);
    pad_to(&out, PE_HEADERSIZE);
    pad_to(&out, (size_t)raw_text);
    buf_bytes(&out, TEXT.d, TEXT.len);
    pad_to(&out, (size_t)raw_ro);
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != SEG_RO) continue;
        pad_to(&out, (size_t)(raw_ro + (g_label_addr[it->label] - L.ro_va)));
        buf_bytes(&out, it->bytes.d, it->bytes.len);
    }
    pad_to(&out, (size_t)raw_data);
    for (int i = 0; i < g_nitem; i++) {
        Item *it = &g_item[i];
        if (it->seg != SEG_DATA) continue;
        pad_to(&out, (size_t)(raw_data + (g_label_addr[it->label] - L.data_va)));
        buf_bytes(&out, it->bytes.d, it->bytes.len);
    }
    for (int i = 0; i < g_ndrel; i++) {
        Item *it = &g_item[g_drel[i].item];
        u64 v = g_label_addr[g_drel[i].label];
        size_t at = (size_t)(raw_data + (g_label_addr[it->label] - L.data_va)) + g_drel[i].off;
        for (int k = 0; k < 8 && at + k < out.len; k++) out.d[at + k] = (u8)(v >> (8 * k));
    }
    pad_to(&out, (size_t)(raw_data + data_raw_sz));
    FILE *f = fopen(path, "wb");
    if (!f) die("无法写出 %s", path);
    fwrite(out.d, 1, out.len, f);
    fclose(f);
    chmod(path, 0755);
    if (!getenv("LING_QUIET")) printf("目标=%s(pe)  .text=%llu .rdata=%llu .data=%llu(bss %llu)  文件=%zu 字节  入口RVA=0x%llx 导入=%d\n",
           TG->name, (unsigned long long)L.text_sz, (unsigned long long)L.ro_sz,
           (unsigned long long)L.data_sz, (unsigned long long)(L.bss_sz - L.data_sz),
           out.len, (unsigned long long)text_rva, g_nimp);
    free(out.d);
}

static void write_binary(const char *path) {
    if (TG->container == CONT_MACHO) { write_macho(path); return; }
    if (TG->container == CONT_PE) { write_pe(path); return; }
    write_elf_impl(path);
}

/* ==========================================================================
 * 11. 驱动
 * ==========================================================================*/

static int entry_label, init_label;

/* 按函数所属模块设好 g_curmod / g_diag_file 再生成 —— 两趟都必须这样，
   否则符号解析走在错误的前缀下，引用标记就会打歪。 */
static void gen_one_func(int i) {
    Func *f = &g_func[i];
    int save_fn = g_cur_fn;
    if (g_silent) g_cur_fn = i;
    static char mb[128];
    const char *save = g_curmod;
    g_diag_file = g_mod[f->mod].path;
    char *dot = strchr(f->name, '.');
    if (dot) { size_t n = (size_t)(dot - f->name); if (n > 127) n = 127;
               memcpy(mb, f->name, n); mb[n] = 0; g_curmod = mb; }
    gen_func(f);
    g_curmod = save;
    g_cur_fn = save_fn;
}

static void gen_start(void) {
    lbl_text(entry_label);
    /* 入口先接住内核递过来的 argc/argv/envp。WrenOS 的 EL0 没有参数向量，
       那就明确写 0 —— 「没有」比「看起来有」诚实。 */
    if (tgt_wrenos()) {
        i_movz(X0, 0, 0);
        i_movabs_patchable(X1, argc_label); i_str(X0, X1, 0);
        i_movabs_patchable(X1, argv_label); i_str(X0, X1, 0);
        i_movabs_patchable(X1, envp_label); i_str(X0, X1, 0);
    } else {
        i_ldr(X0, XSP, 0);                          /* argc */
        i_movabs_patchable(X1, argc_label); i_str(X0, X1, 0);
        i_add_i(X0, XSP, 8);                        /* argv */
        i_movabs_patchable(X1, argv_label); i_str(X0, X1, 0);
        i_ldr(X1, XSP, 0);
        i_add_i(X1, X1, 1); i_lsl(X1, X1, 3);
        i_add_r(X0, X0, X1);                        /* envp = argv + (argc+1)*8 */
        i_movabs_patchable(X1, envp_label); i_str(X0, X1, 0);
    }
    i_bl(init_label);
    int mi = func_find("main");
    if (mi < 0) {
        /* root 模块叫 main，所以入口函数登记为 "main.main" */
        for (int i = 0; i < g_nfunc; i++)
            if (!strcmp(g_func[i].name, "main.main")) { mi = i; break; }
    }
    if (mi < 0) {
        /* 入口是「用户那个文件」里的事，报错要指回用户文件，
           不能顶着刚才加载的最后一个库文件（io.ling）的名字。 */
        g_diag_file = O.srcfile;
        die("找不到入口函数 main()。可执行程序需要 '%s' 里有一个 'fn main() -> int'\n"
            "    如果这个文件是被别的文件引入的库模块，请直接编译那个有 main 的文件。",
            O.srcfile ? O.srcfile : "源文件");
    }
    note_call(mi);                  /* 入口是 _start 直接 bl 的，不经过 tc */
    i_bl(g_func[mi].label);
    emit_svc(TG->exit_nr, 0);                                 /* 退出，不需要 errno 修正 */
}

static int build(const char *rootfile, const char *outpath) {
    char p[1400];
    snprintf(p, sizeof p, "%s", rootfile);
    O.srcfile = rootfile;
    mod_load("main", rootfile, 1);
    const char *need[] = { "sys", "mem", "str", "io", NULL };
    for (int i = 0; need[i]; i++)
        if (mod_find(need[i]) < 0 && locate_module(need[i], p, sizeof p))
            mod_load(need[i], p, 0);

    for (int i = 0; i < g_nmod; i++) reg_funcs_module(&g_mod[i], i);
    for (int i = 0; i < g_nmod; i++) reg_globals_module(&g_mod[i], i);

    /* 依赖指纹：模块名 @ 包版本 # 源内容哈希。烘进二进制，运行期可查。 */
    g_deps_len = 0;
    g_deps_len += snprintf(g_deps_text + g_deps_len, sizeof g_deps_text - g_deps_len,
                           "ling %s, target=%s\n", LING_VERSION_STR, TG->name);
    for (int i = 0; i < g_nminf; i++)
        g_deps_len += snprintf(g_deps_text + g_deps_len, sizeof g_deps_text - g_deps_len,
                               "%-14s %-10s %016llx\n", g_minf[i].name, g_minf[i].version,
                               (unsigned long long)g_minf[i].hash);
    if (O.print_deps) {
        fputs(g_deps_text, stdout);
        if (O.deps_only) return 0;
    }

    entry_label = label_new();
    init_label  = label_new();
    {
        int a = item_new(SEG_BSS, 8); g_item[a].size = 8; argc_label = g_item[a].label;
        int v = item_new(SEG_BSS, 8); g_item[v].size = 8; argv_label = g_item[v].label;
        int e = item_new(SEG_BSS, 8); g_item[e].size = 8; envp_label = g_item[e].label;
    }
    heap_item   = item_new(SEG_BSS, 8);
    g_item[heap_item].size = (int)O.heap_size;
    heap_label  = item_label(heap_item);

    deps_label = intern_str(g_deps_text, (int)g_deps_len);

    /* 第一趟（静默）：把整套语义+生成流程走一遍但不落一个字节，
       目的是让 tc 顺手把「谁被引用过」记下来 —— 翎没有头文件也没有独立的
       声明阶段，复用生成流程做引用分析最省，也不会和真实调用规则脱节。 */
    if (O.dce) {
        g_nedges = 0;
        /* 只清引用计数与边表；live 里登记阶段（全局初值取函数地址）打的根要留着 */
        for (int i = 0; i < g_nfunc; i++) { g_func[i].referenced = 0; }
        g_silent = 1;
        gen_start();
        gen_init_fn(init_label);
        for (int i = 0; i < g_nfunc; i++) gen_one_func(i);   /* 也要按模块设好 g_curmod */
        g_silent = 0;
        /* 可达性闭包：从根出发沿调用边取不动点。
           只被「自己已经死了的函数」引用到的函数，这轮就会被剔掉。 */
        for (;;) {                                        /* 不动点 */
            int moved = 0;
            for (int k = 0; k < g_nedges; k++) {
                int from = g_edges[k].from, to = g_edges[k].to;
                if (from >= 0 && to >= 0 && to < g_nfunc && g_func[from].live && !g_func[to].live) {
                    g_func[to].live = 1; moved = 1;
                }
            }
            if (!moved) break;
        }
        TEXT.len = 0; g_nfix = 0; g_nlbls = 0; g_edept = 0;
        memcpy_label = -1;                      /* 支持例程第二趟重新落字节 */
        for (int i = 0; i < g_nfunc; i++) { g_func[i].generated = 0; g_func[i].referenced = 0; }
        for (int i = 0; i < g_nimp; i++) g_imp_made[i] = 0;
    }

    gen_start();
    gen_init_fn(init_label);
    int kept = 0, cut = 0;
    /* 第二趟里 call_runtime/note_call 落在非静默分支 → 会直接把被调函数保活 ✓ */
    for (int i = 0; i < g_nfunc; i++) {
        if (O.dce && !g_func[i].live) { cut++; continue; }   /* 入口不可达：不落字节 */
        kept++;
        gen_one_func(i);
    }
    if (O.verbose)
        printf("引用分析：保留 %d 个函数，剔除 %d 个未被引用的\n", kept, cut);
    make_idata_item();
    layout();
    if (O.verbose) {                                        /* 符号表：把 PC 对回函数名 */
        printf("---- 符号表 ----\n");
        printf("0x%llx  _start  (入口)\n", (unsigned long long)L.text_va);
        for (int i = 0; i < g_nfunc; i++)
            if (g_func[i].generated)
                printf("0x%llx  %s\n", (unsigned long long)g_label_addr[g_func[i].label],
                       g_func[i].name);
        printf("0x%llx  __memcpy\n", (unsigned long long)(memcpy_label >= 0 ? g_label_addr[memcpy_label] : 0));
        printf("0x%llx  __ling_init\n", (unsigned long long)g_label_addr[init_label]);
    }
    L.entry = g_label_addr[entry_label];
    if (!L.entry) die("内部错误：入口地址为 0");
    /* 布局定了再补一次分支补丁：入口值只影响 e_entry，不影响指令 */
    write_binary(outpath);
    return 1;
}

/* --dump-enc：把编码器的输出交给 tools/enc_check.py 与 GNU as 对照 */
static void dump_enc(void) {
    #define DUMP(desc, call) do { \
        size_t p = TEXT.len; call; printf("%08x\t%s\n", *(u32*)(TEXT.d + p), desc); } while (0)
    TEXT.len = 0;
    DUMP("add x3, x17, x23", i_add_r(3,17,23));
    DUMP("sub x3, x17, x23", i_sub_r(3,17,23));
    DUMP("and x3, x17, x23", i_and_r(3,17,23));
    DUMP("orr x3, x17, x23", i_orr_r(3,17,23));
    DUMP("eor x3, x17, x23", i_eor_r(3,17,23));
    DUMP("mul x3, x17, x23", i_mul(3,17,23));
    DUMP("sdiv x3, x17, x23", i_sdiv(3,17,23));
    DUMP("udiv x3, x17, x23", i_udiv(3,17,23));
    DUMP("neg x3, x17", i_neg(3,17));
    DUMP("mvn x3, x17", i_mvn(3,17));
    DUMP("cmp x3, x17", i_cmp_r(3,17));
    DUMP("cmp x3, #8", i_cmp_i(3,8));
    DUMP("add x3, x17, #8", i_add_i(3,17,8));
    DUMP("sub x3, x17, #8", i_sub_i(3,17,8));
    DUMP("mov x3, #0xabcd", i_movz(3,0xabcd,0));
    DUMP("movz x3, #0xabcd, lsl #16", i_movz(3,0xabcd,1));
    DUMP("movk x3, #0xabcd, lsl #32", i_movk(3,0xabcd,2));
    DUMP("movk x3, #0xabcd, lsl #48", i_movk(3,0xabcd,3));
    DUMP("lsl x3, x3, #0", i_lsl(3,3,0));
    DUMP("lsl x3, x17, #3", i_lsl(3,17,3));
    DUMP("lsr x3, x17, #17", i_lsr(3,17,17));
    DUMP("asr x3, x17, #17", i_asr(3,17,17));
    DUMP("lsl x3, x17, x23", i_lslv(3,17,23));
    DUMP("lsr x3, x17, x23", i_lsrv(3,17,23));
    DUMP("asr x3, x17, x23", i_asrv(3,17,23));
    DUMP("ldr x3, [x17]", i_ldr(3,17,0));
    DUMP("ldr x3, [x17, #4088]", i_ldr(3,17,4088));
    DUMP("str x3, [x17, #64]", i_str(3,17,64));
    DUMP("ldrb w3, [x17, #64]", i_ldrb(3,17,64));
    DUMP("strb w3, [x17, #64]", i_strb(3,17,64));
    DUMP("ldur x3, [x17, #-8]", i_ldurb(3,17,-8));
    DUMP("stur x3, [x17, #-8]", i_sturb(3,17,-8));
    DUMP("ldp x3, x17, [x19]", i_ldp(3,17,19,0));
    DUMP("stp x3, x17, [x19]", i_stp(3,17,19,0));
    DUMP("stp x3, x17, [sp, #64]!", i_stp_pre(3,17,31,8));
    DUMP("ldp x3, x17, [sp], #64", i_ldp_post(3,17,31,8));
    DUMP("stp x29, x30, [sp, #-16]!", i_stp_pre(29,30,31,-2));
    DUMP("ldp x29, x30, [sp], #16", i_ldp_post(29,30,31,2));
    DUMP("csel x3, x17, x23, eq", i_csel(3,17,23,CC_EQ));
    DUMP("cset x3, lt", i_cset(3,CC_LT));
    DUMP("cset x3, eq", i_cset(3,CC_EQ));
    DUMP("svc #5", i_svc(5));
    DUMP("brk #0x300", i_brk(0x300));
    DUMP("ret", i_ret());
    DUMP("blr x9", i_blr(9));
    DUMP("mov x3, x17", i_mov(3,17));
    printf("# 0x400000+0x10 label refs\n");
    { size_t p = TEXT.len; (void)p; }
    #undef DUMP
}


/* ------------------------------------------------------------ 进程内执行器
 * Android 10+ 的 W^X 策略：普通 App 不能 exec 自己可写目录里的文件
 * （execve 直接 EACCES，chmod 755 也没用）。但「把代码加载进内存再跳进去」
 * 不受这条限制 —— 而这正是装载器做的事。lingc 自己躺在 nativeLibraryDir
 * 里（那个目录可执行），所以让它来当这个装载器：
 *
 *   lingc --exec 产物 [参数...]
 *
 * 按程序头把 PT_LOAD 段 mmap 到它自己的虚拟地址，mprotect 成对应权限，
 * 然后跳到入口点。产物是固定基址、无重定位表、段紧排的形态，
 * 所以只要基址没被占，整体搬运就是正确的。
 */
/* ELF64 的最小结构定义：不依赖 <elf.h>（musl 与 bionic 上不保证存在） */
typedef struct { unsigned char e_ident[16]; unsigned short e_type, e_machine;
                 unsigned int e_version; unsigned long long e_entry, e_phoff, e_shoff;
                 unsigned int e_flags; unsigned short e_ehsize, e_phentsize, e_phnum,
                 e_shentsize, e_shnum, e_shstrndx; } LEhdr;
typedef struct { unsigned int p_type, p_flags; unsigned long long p_offset, p_vaddr,
                 p_paddr, p_filesz, p_memsz, p_align; } LPhdr;
#define LPT_LOAD 1
#define LELFCLASS64 2

static int ling_exec(const char *path, int argc, char **argv) {
#if LING_HOST_SELFEXEC
    int fd = open(path, O_RDONLY);
    if (fd < 0) { fprintf(stderr, "lingc --exec: 打不开 %s\n", path); return 127; }

    LEhdr eh;
    if (read(fd, &eh, sizeof eh) != (ssize_t)sizeof eh) { close(fd); return 127; }
    if (memcmp(eh.e_ident, "\x7f\x45\x4c\x46", 4) || eh.e_ident[4] != LELFCLASS64) {
        fprintf(stderr, "lingc --exec: %s 不是 ELF64\n", path); close(fd); return 127;
    }
    if (eh.e_phnum > 16) { close(fd); return 127; }
    LPhdr ph[16];
    lseek(fd, (off_t)eh.e_phoff, SEEK_SET);
    if (read(fd, ph, sizeof(LPhdr) * eh.e_phnum) !=
        (ssize_t)(sizeof(LPhdr) * eh.e_phnum)) { close(fd); return 127; }

    /* 先看基址是否可用：用 MAP_FIXED_NOREPLACE 探一下，被占就报清楚 */
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != LPT_LOAD) continue;
        u64 start = ph[i].p_vaddr & ~0xFFFull;
        u64 end   = (ph[i].p_vaddr + ph[i].p_memsz + 0xFFF) & ~0xFFFull;
        void *m = mmap((void *)start, (size_t)(end - start), PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (m == MAP_FAILED) {
            fprintf(stderr,
                "lingc --exec: 地址 0x%llx 已被占用，装不下这个产物。\n"
                "  用 --base=0x... 换一个空闲基址重新编译即可。\n",
                (unsigned long long)start);
            close(fd);
            return 127;
        }
        munmap(m, (size_t)(end - start));
    }

    /* 正式映射并拷入 */
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != LPT_LOAD) continue;
        u64 start = ph[i].p_vaddr & ~0xFFFull;
        u64 end   = (ph[i].p_vaddr + ph[i].p_memsz + 0xFFF) & ~0xFFFull;
        size_t sz = (size_t)(end - start);
        int prot = PROT_READ;
        if (ph[i].p_flags & 2) prot |= PROT_WRITE;
        if (ph[i].p_flags & 1) prot |= PROT_EXEC;
        void *m = mmap((void *)start, sz, prot,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (m == MAP_FAILED) {
            fprintf(stderr, "lingc --exec: 映射 0x%llx 失败\n", (unsigned long long)start);
            close(fd); return 127;
        }
        if (ph[i].p_filesz) {
            lseek(fd, (off_t)ph[i].p_offset, SEEK_SET);
            size_t left = (size_t)ph[i].p_filesz;
            char *dst = (char *)(uintptr_t)ph[i].p_vaddr;
            while (left) {
                ssize_t n = read(fd, dst, left);
                if (n <= 0) break;
                dst += n; left -= (size_t)n;
            }
        }
    }
    close(fd);

    /* 入口在 text 段里，那段已经是 R+X。
       关键：产物按 Linux 进程启动的约定，从 [sp] 读 argc、[sp+8] 读 argv。
       我们是「在自己进程里跳进去」，栈上没有那套布局，所以得按 ABI 手工铺一个：
       sp -> [argc][argv0][argv1]...[NULL][envp NULL]。 */
    {
        size_t need = (size_t)(argc + 3) * 16 + 64;
        char *stk = (char *)mmap(NULL, need, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (stk == MAP_FAILED) { fprintf(stderr, "lingc --exec: 分配栈失败\n"); return 127; }
        unsigned long long *sp = (unsigned long long *)(stk + need - 32);
        sp = (unsigned long long *)((unsigned long long)sp & ~15ull);
        sp[0] = (unsigned long long)argc;
        for (int i = 0; i < argc; i++)
            sp[1 + i] = (unsigned long long)argv[i];
        sp[1 + argc] = 0;                 /* argv 终止 NULL */
        sp[2 + argc] = 0;                 /* envp 终止 NULL（当前不传环境） */

        void (*entry)(int, char **) = (void (*)(int, char **))(uintptr_t)eh.e_entry;
        __asm__ volatile(
            "mov sp, %0\n"
            "blr %1\n"
            : : "r"(sp), "r"(entry) : "memory");
    }
    return 0;                      /* 正常不会走到这里（程序自己 exit） */
#else
    /* Windows 宿主：没有 mmap/mprotect/改 sp 跳入口这套东西，
       而且产物是 AArch64，本来也跳不进去。交叉编译场景不需要它。 */
    (void)path; (void)argc; (void)argv;
    fprintf(stderr, "lingc --exec: 这个宿主不支持进程内执行（需要 aarch64 + POSIX）。\n"
                    "  在 Windows 上请把产物拷到 AArch64 机器跑，或 qemu-aarch64。\n");
    return 127;
#endif
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    /* 先把命令行参数从本地代码页（GBK）翻成 UTF-8，再把控制台输出设成 UTF-8：
       否则「文件明明在，却说找不到」和满屏乱码都从这儿来。 */
    win_argv_to_utf8(argc, argv);
    win_console_utf8();
#endif
    O.target = 0;
    O.base_va = g_targets[0].base_va;
    O.heap_size = 0;                 /* 按目标给默认值 */
    O.bounds_check = 1;
    O.dce = 1;   /* 默认开启引用剔除；--no-dce 回到「全编进去」 */
    O.nil_check = 1;   /* 空指针检查默认开：段错误什么都不说，代价只是每次解引用多两条指令 */
    types_init();
    const char *root = NULL, *out = NULL;
    int run = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *ts = NULL;
        if (!strcmp(a, "-t") && i + 1 < argc) ts = argv[++i];
        else if (!strncmp(a, "-t=", 3)) ts = a + 3;
        else if (!strncmp(a, "--target=", 9)) ts = a + 9;
        if (ts) {
            int found = -1;
            for (int k = 0; g_targets[k].name; k++)
                if (!strcmp(g_targets[k].name, ts)) { found = k; break; }
            if (found < 0) {
                fprintf(stderr, "lingc: 未知目标 '%s'。可选：", ts);
                for (int k = 0; g_targets[k].name; k++) fprintf(stderr, "%s ", g_targets[k].name);
                fprintf(stderr, "\n");
                exit(1);
            }
            TGT_INDEX = found; TG = &g_targets[found]; O.target = found;
            O.base_va = TG->base_va;
            continue;
        }
        if (!strncmp(a, "--base=", 7)) {
            O.base_va = strtoull(a + 7, NULL, 0);
            continue;
        }
        if (!strcmp(a, "--exec")) {
            if (i + 1 >= argc) { fprintf(stderr, "lingc: --exec 后面要给产物路径\n"); exit(2); }
            O.exec_file = argv[++i];
            O.exec_argv[O.exec_argc++] = argv[i];
            while (i + 1 < argc && O.exec_argc < 32) O.exec_argv[O.exec_argc++] = argv[++i];
            continue;
        }
        if (!strcmp(a, "--wrenos")) {
            TGT_INDEX = 0; TG = &g_targets[0]; O.base_va = TG->base_va;
        } else if (!strcmp(a, "--linux")) {
            TGT_INDEX = 1; TG = &g_targets[1]; O.base_va = TG->base_va;
        } else if (!strcmp(a, "--targets")) {
            for (int k = 0; g_targets[k].name; k++)
                printf("%-9s 容器=%-5s 约定=%-26s rt=%s/sys.ling 基址=0x%llx 堆=%zuK\n",
                       g_targets[k].name,
                       g_targets[k].container == CONT_ELF ? "elf" :
                       (g_targets[k].container == CONT_MACHO ? "macho" : "pe"),
                       g_targets[k].abi_name, g_targets[k].rt,
                       (unsigned long long)g_targets[k].base_va, g_targets[k].heap / 1024);
            return 0;
        } else if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strncmp(a, "-o", 2) && a[2]) out = a + 2;
        else if (!strcmp(a, "--heap") && i + 1 < argc) O.heap_size = (size_t)atol(argv[++i]);
        else if (!strncmp(a, "--heap=", 7)) O.heap_size = (size_t)atol(a + 7);
        else if (!strcmp(a, "--no-bounds")) O.bounds_check = 0;
        else if (!strcmp(a, "--no-div-check")) O.no_div_check = 1;
        else if (!strcmp(a, "--no-dce")) O.dce = 0;
        else if (!strcmp(a, "--nil-check")) O.nil_check = 1;
        else if (!strcmp(a, "--no-nil-check")) O.nil_check = 0;
        else if (!strcmp(a, "--allow-int-ptr")) O.allow_int_ptr = 1;
        else if (!strcmp(a, "--base") && i + 1 < argc) O.base_va = strtoull(argv[++i], 0, 0);
        else if (!strcmp(a, "-I") && i + 1 < argc) {
            if (O.nimp >= 8) die("搜索路径过多");
            snprintf(O.imp[O.nimp++], 512, "%s", argv[++i]);
        } else if (!strncmp(a, "-I", 2) && a[2]) {
            if (O.nimp >= 8) die("搜索路径过多");
            snprintf(O.imp[O.nimp++], 512, "%s", a + 2);
        }
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) O.verbose = 1;
        else if (!strcmp(a, "--run")) run = 1;
        else if (!strcmp(a, "--deps")) { O.print_deps = 1; O.deps_only = 1; }
        else if (!strcmp(a, "--print-deps")) O.print_deps = 1;
        else if (!strcmp(a, "--dump-enc")) { O.dump_enc_flag = 1;
            buf_need(&TEXT, 4096); dump_enc(); return 0;
        } else if (!strcmp(a, "--version")) { printf("翎 (Ling) lingc %s\n", LING_VERSION_STR); return 0; }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            printf(
"用法: lingc [选项] 文件.ling\n"
"  --target=wrenos|linux   生成对应系统的可执行 ELF（默认 wrenos）\n"
"  -o 路径                 输出文件（默认 <名>.ling.o 之外另可指定）\n"
"  --heap=N                语言堆（.bss 静态区）字节数；默认 wrenos=16384, linux=262144\n"
"  --no-bounds             关闭下标越界检查（更小更快）\n"
 "  --no-div-check          关闭除零检查（默认开；关掉后 / 0 会静默得 0）\n"
 "  --nil-check             开启空指针解引用检查（默认已开）\n"
 "  --no-nil-check          关闭空指针检查（更小更快，崩溃时只剩 Segfault）\n"
"  --allow-int-ptr         允许整数直接赋给指针\n"
"  -I 目录                 追加模块搜索路径\n"
"  --run                   编译后直接运行（仅 --target=linux）\n"
"  --dump-enc              输出机器码编码表（供 tools/enc_check.py 对照）\n"
"  -v                      打印每个函数的栈帧大小\n");
            return 0;
        } else if (a[0] == '-') die("未知选项 '%s'（lingc --help）", a);
        else root = a;
    }
    if (O.dump_enc_flag) return 0;
    if (O.exec_file) return ling_exec(O.exec_file, O.exec_argc, O.exec_argv);
    if (!root) die("缺少源文件。用法：lingc 文件.ling");
    if (O.base_va) TG = TG;            /* 基址已由 --base 覆盖，别再用目标默认值冲掉 */
    if (!O.heap_size) O.heap_size = TG->heap;

    /* LING_HOME：环境变量优先，否则从可执行文件位置推断 */
#if defined(_WIN32)
    /* Windows 的 argv[0] 是 "build\lingc.exe" 这种形状：先归一成 '/'，
       否则下面的 strrchr(argv[0], '/') 找不到分隔符，会退化成 "rt" 相对路径。
       用户传进来的源文件路径、-I 路径同样处理（CRT 两种分隔符都收，但
       pkg_info_for / locate_module 是按 '/' 往上找目录的）。 */
    if (argc > 0 && argv[0]) win_path_norm(argv[0]);
    if (root) win_path_norm((char *)root);
    for (int i = 0; i < O.nimp; i++) win_path_norm(O.imp[i]);
#endif
    const char *env = getenv("LING_HOME");
    if (env && *env) snprintf(O.linghome, sizeof O.linghome, "%s", env);
    else {
        char *sl = strrchr(argv[0], '/');
        if (sl) {
            size_t n = (size_t)(sl - argv[0]);
            snprintf(O.linghome, sizeof O.linghome, "%.*s/../rt", (int)n, argv[0]);
        } else snprintf(O.linghome, sizeof O.linghome, "rt");
    }
#if defined(_WIN32)
    win_path_norm(O.linghome);
#endif
    char outbuf[1600];
    if (!out) {
        const char *base = strrchr(root, '/'); base = base ? base + 1 : root;
        snprintf(outbuf, sizeof outbuf, "%s.%s.o", base, target_dir());
        for (char *q = outbuf; *q; q++) if (*q == '/' && q != outbuf) { }
        out = outbuf;
    }
    build(root, out);
    if (run) {
        if (TG->abi != ABIR_LINUX)
            die("--run 目前只对 linux/android 目标有效（本机就是 Android 上的 Linux 内核）。"
                "WrenOS 请用 scripts/wrenos-run.sh 在 QEMU 里跑");
#if LING_HOST_SELFEXEC
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) { execl(out, out, (char*)0); _exit(127); }
        int st = 0; waitpid(pid, &st, 0);
        if (WIFEXITED(st)) return WEXITSTATUS(st);
        return 128 + WTERMSIG(st);
#else
        die("--run 需要宿主就是 AArch64 目标机（Windows 宿主只能交叉编译）。"
            "请把 %s 拷到 AArch64 Linux/Android，或 qemu-aarch64 里跑", out);
#endif
    }
    return 0;
}

/* --------------------------------------------------------- 表达式生成 */
static void gen_expr(Node *e) {
    if (!e->tyc) tc_expr(e);
    switch (e->kind) {
        case X_NUM: movabs_imm(X0, (u64)e->num); return;
        case X_STR: i_movabs_patchable(X0, intern_str(e->name, e->flag)); return;
        case X_NIL: i_movz(X0, 0, 0); return;
        case X_SIZEOF: movabs_imm(X0, 0); return;

        case X_ID: {
            int li = local_find(e->name);
            if (li >= 0) {
                Local *l = &g_local[li];
                if (is_aggregate(l->ty)) {
                    if (l->byref) load_at(X0, X29, l->off);
                    else emit_frame_addr(X0, l->off);
                    return;
                }
                emit_load_w(X0, X29, l->off, l->ty);
                return;
            }
            int gi = glob_find(e->name);
            if (gi >= 0) {
                Global *g = &g_glob[gi];
                i_movabs_patchable(X1, g->label);
                if (is_aggregate(g->ty)) { i_mov(X0, X1); return; }
                emit_load_w(X0, X1, 0, g->ty);
                return;
            }
            int fi = func_find(e->name);
            if (fi >= 0) { i_movabs_patchable(X0, g_func[fi].label); return; }
            die(undef_hint(e->name), e->line, e->name);
        }
        case X_INDEX:
        case X_FIELD: {
            if (e->kind == X_FIELD && e->flag == 2) {   /* 模块里的函数值 */
                i_movabs_patchable(X0, g_func[e->fn].label);
                return;
            }
            if (e->kind == X_FIELD && e->flag == 5)
                die("翎:%d: '%s' 是模块名，不能当值用", (int)e->line, e->name);
            if (e->kind == X_FIELD && (e->flag == 2 || e->flag == 4)) {
                /* flag2 = 模块函数值，flag4 = UFCS 方法值：都是「取函数地址」 */
                i_movabs_patchable(X0, g_func[e->fn].label);
                return;
            }
            if (e->kind == X_FIELD && e->flag == 3) {   /* 模块里的全局变量 */
                int gi = glob_find_name(qualified_of(e));
                if (gi < 0) die("翎:%d: 找不到全局 '%s'", (int)e->line, e->name);
                i_movabs_patchable(X1, g_glob[gi].label);
                if (is_aggregate(e->ty)) { i_mov(X0, X1); return; }
                emit_load_w(X0, X1, 0, e->ty);
                return;
            }
            if (e->kind == X_FIELD && e->flag) {
                gen_expr(e->a);
                Type *bt = e->a->ty;
                if (!strcmp(e->name, "data")) {
                    i_add_i(X0, X0, bt->kind == TY_SLICE ? 16 : 8);
                } else {
                    i_ldr(X0, X0, !strcmp(e->name, "cap") ? 8 : 0);
                }
                return;
            }
            gen_addr(e);
            if (is_aggregate(e->ty)) return;
            emit_load_w(X0, X0, 0, e->ty);
            return;
        }
        case X_UN: {
            switch ((int)e->num) {
                case TK_MINUS: gen_expr(e->a); i_neg(X0, X0); return;
                case TK_TILDE: gen_expr(e->a); i_mvn(X0, X0); return;
                case TK_BANG:  gen_expr(e->a); i_cmp_i(X0, 0); i_cset(X0, CC_EQ); return;
                case TK_STAR: {
                    gen_expr(e->a);
                    if (O.nil_check) {
                        int ok = label_new();
                        i_cmp_i(X0, 0); i_bcond(CC_NE, ok);
                        { const char *w = where_str(e->line);
                          i_movabs_patchable(X0, intern_str(w, (int)strlen(w))); }
                        call_runtime("mem.nul_at", 1);      /* 不返回 */
                        lbl_text(ok);
                    }
                    if (is_aggregate(e->ty)) return;
                    emit_load_w(X0, X0, 0, e->ty);
                    return;
                }
                case TK_AMP: gen_addr(e->a); return;
            }
            die("翎:%d: 未知一元运算", e->line);
        }
        case X_TERNARY: {
            int els = label_new(), end = label_new();
            gen_expr(e->a);
            i_cbz(X0, els, 0);
            gen_expr(e->b); i_push(X0); i_b(end);
            lbl_text(els);
            gen_expr(e->c); i_push(X0);
            lbl_text(end);
            i_pop(X0);
            return;
        }
        case X_NEW: {
            Type *st = e->ty;                     /* []T */
            int n = e->nlist, esz = elem_size(st->elem);
            movabs_imm(X0, (u64)(16 + n * esz));
            {
                int si = new_local("#需", &T_INT);
                store_at(X0, X29, g_local[si].off);
                call_runtime("mem.alloc", 1);
                check_alloc_ok(g_local[si].off);
            }
            i_push(X0);                           /* 保住切片头 */
            movabs_imm(X1, (u64)n);   i_str(X1, X0, 0);
            i_add_i(X1, X0, 16);      i_str(X1, X0, 8);
            for (int i = 0; i < n; i++) {
                gen_expr(e->list[i]);
                i_ldr(X1, XSP, 0);
                emit_store_w(X0, X1, (i64)(16 + i * esz), e->list[i]->ty);
            }
            i_pop(X0);
            return;
        }
        case X_ASSIGN: {
            Node *lhs = e->a, *rhs = e->b;
            gen_addr(lhs);
            Type *lt = lhs->ty;
            i_push(X0);
            int compound = e->flag && e->flag != TK_EQ;
            if (compound) {
                i_ldr(X1, XSP, 0);
                emit_load_w(X1, X1, 0, lt);
                i_push(X1);
            }
            gen_expr(rhs);
            /* 复合赋值里的 `/=` `%=`: 和二元 `/` `%` 一样要判零。
               以前只给二元运算加了检查，`x /= 0` 会静默得 0 —— 同一类错误、
               两条路径，只补一条等于没补。X0 是右操作数，判完不返回就不影响它。 */
            if (compound && (e->flag == TK_SLASH || e->flag == TK_PERCENT) && !O.no_div_check) {
                int ok = label_new();
                i_cmp_i(X0, 0); i_bcond(CC_NE, ok);
                { const char *w = where_str(e->line);
                  i_movabs_patchable(X0, intern_str(w, (int)strlen(w))); }
                call_runtime("mem.divz", 1);                /* 不返回 */
                lbl_text(ok);
            }
            if (compound) {
                i_pop(X1);
                switch (e->flag) {
                    case TK_PLUS:  i_add_r(X0, X1, X0); break;
                    case TK_MINUS: i_sub_r(X0, X1, X0); break;
                    case TK_STAR:  i_mul(X0, X1, X0); break;
                    case TK_SLASH: i_sdiv(X0, X1, X0); break;
                    case TK_PERCENT: i_sdiv(X9, X1, X0); i_msub(X0, X9, X0, X1); break;
                    case TK_AMP:   i_and_r(X0, X1, X0); break;
                    case TK_BAR:   i_orr_r(X0, X1, X0); break;
                    case TK_CARET: i_eor_r(X0, X1, X0); break;
                    case TK_SHL:   i_lslv(X0, X1, X0); break;
                    case TK_SHR:   i_asrv(X0, X1, X0); break;
                    default: die("翎:%d: 不支持的复合赋值", e->line);
                }
            }
            i_pop(X1);
            if (is_aggregate(lt)) emit_copy(X1, X0, type_size(lt));
            else emit_store_w(X0, X1, 0, lt);
            return;
        }
        case X_BIN: {
            int op = (int)e->num;
            if (op == TK_ANDAND || op == TK_OROR) {
                int sc = label_new(), end = label_new();
                gen_expr(e->a);
                i_cbz(X0, sc, op == TK_OROR);
                gen_expr(e->b);
                i_b(end);
                lbl_text(sc);
                movabs_imm(X0, op == TK_ANDAND ? 0 : 1);
                lbl_text(end);
                return;
            }
            if ((op == TK_EQEQ || op == TK_NEQ) && e->a->ty->kind == TY_STR &&
                e->b->ty->kind == TY_STR) {
                gen_expr(e->a); i_push(X0);
                gen_expr(e->b); i_pop(X1);
                i_mov(X2, X0); i_mov(X0, X1); i_mov(X1, X2);
                call_runtime("str.eq", 2);
                if (op == TK_NEQ) { i_cmp_i(X0, 0); i_cset(X0, CC_EQ); }
                return;
            }
            if (op == TK_PLUS && e->a->ty->kind == TY_STR && e->b->ty->kind == TY_STR) {
                gen_expr(e->a); i_push(X0);
                gen_expr(e->b); i_pop(X1);
                i_mov(X2, X0); i_mov(X0, X1); i_mov(X1, X2);
                call_runtime("str.concat", 2);
                return;
            }
            if (op == TK_PLUS && type_is_ptrish(e->a->ty) && type_is_intlike(e->b->ty)) {
                /* p + i ：地址 = p + i*元素大小（i 先求值再求 p，保持从左到右
                   的观察顺序：这里左操作数是 p，所以先 p 后 i） */
                int esz = e->a->ty->kind == TY_STR ? 1 : elem_size(index_elem(e->a->ty));
                gen_expr(e->a); i_push(X0);            /* p */
                gen_expr(e->b); i_pop(X1);             /* x0 = i, x1 = p */
                if (esz > 1) {
                    movabs_imm(X9, (u64)esz);
                    i_mul(X9, X0, X9);                 /* i*esz */
                    i_add_r(X0, X1, X9);
                } else {
                    i_add_r(X0, X1, X0);
                }
                return;
            }
            if (op == TK_MINUS && type_is_ptrish(e->a->ty) && type_is_intlike(e->b->ty)) {
                int esz = e->a->ty->kind == TY_STR ? 1 : elem_size(e->a->ty->elem);
                gen_expr(e->a); i_push(X0);
                gen_expr(e->b); i_pop(X1);
                if (esz > 1) { movabs_imm(X9, (u64)esz); i_mul(X0, X0, X9); }
                i_sub_r(X0, X1, X0);
                return;
            }
            if (op == TK_MINUS && type_is_ptrish(e->a->ty) && type_is_ptrish(e->b->ty)) {
                int esz = e->a->ty->kind == TY_STR ? 1 : elem_size(e->a->ty->elem);
                gen_expr(e->a); i_push(X0);
                gen_expr(e->b); i_pop(X1);
                i_sub_r(X0, X1, X0);
                if (esz > 1) { movabs_imm(X1, (u64)esz); i_sdiv(X0, X0, X1); }
                return;
            }
            gen_expr(e->a); i_push(X0);
            gen_expr(e->b); i_pop(X1);
            /* 整数除法/取模：AArch64 的 sdiv/udiv 遇到除数为 0 **不陷入**，
               而是悄悄给出 0。那样 7/0 会算成 0 继续跑，属于最危险的错误
               （结果错了却毫无提示）。所以这里显式判一次零，命中就报位置并退出。
               NaN/Inf 之类是浮点的事，翎 v1 没有浮点，故只处理整数这条路。 */
            if ((op == TK_SLASH || op == TK_PERCENT) && !O.no_div_check) {
                int ok = label_new();
                i_cmp_i(X0, 0); i_bcond(CC_NE, ok);
                { const char *w = where_str(e->line);
                  i_movabs_patchable(X0, intern_str(w, (int)strlen(w))); }
                call_runtime("mem.divz", 1);                /* 不返回 */
                lbl_text(ok);
            }
            switch (op) {
                case TK_PLUS:  i_add_r(X0, X1, X0); return;
                case TK_MINUS: i_sub_r(X0, X1, X0); return;
                case TK_STAR:  i_mul(X0, X1, X0); return;
                case TK_SLASH: i_sdiv(X0, X1, X0); return;
                case TK_PERCENT: i_sdiv(X9, X1, X0); i_msub(X0, X9, X0, X1); return;
                case TK_AMP:   i_and_r(X0, X1, X0); return;
                case TK_BAR:   i_orr_r(X0, X1, X0); return;
                case TK_CARET: i_eor_r(X0, X1, X0); return;
                case TK_SHL:   i_lslv(X0, X1, X0); return;
                case TK_SHR:   i_asrv(X0, X1, X0); return;
                default: break;
            }
            {
                int cc = op == TK_LT ? CC_LT : op == TK_GT ? CC_GT :
                         op == TK_LE ? CC_LE : op == TK_GE ? CC_GE :
                         op == TK_EQEQ ? CC_EQ : CC_NE;
                i_cmp_r(X1, X0);
                i_cset(X0, cc);
                return;
            }
        }
        case X_CALL: gen_call(e); return;
        default: die("翎:%d: 这里不能生成代码", e->line);
    }
}
