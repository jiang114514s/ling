/* ============================================================================
 * ling.c — 翎的命令行入口（发行包里就是这一个 ling.exe，像 python.exe 那样用）
 *
 *   ling                    进入交互式（REPL）
 *   ling 程序.ling [参数…]   编译并运行
 *   ling run 程序.ling       同上
 *   ling build 程序.ling [-t 目标] [-o 产物]
 *   ling x 产物 [参数…]      直接执行已有的 AArch64 产物（ELF64/Mach-O64/PE，不重编）
 *   ling targets / version / enc / test
 *
 * 实现方式：调同目录的 lingc.exe 把源码编成 AArch64 产物，然后在**本进程内**
 * 用 a64vm（src/a64vm.c，直接 include 进来）解释执行。所以：
 *   · 不需要用户装 Python / qemu / WSL；
 *   · 源码 → 真机器码 → 执行，中间没有第二套语义；
 *   · 同一份源码编给 linux / darwin / freebsd / wrenos 都能在这台机器上跑起来验。
 * ==========================================================================*/
#define A64VM_NO_MAIN
#include "a64vm.c"

#include <process.h>
#include <direct.h>

#ifndef LING_VER
#define LING_VER "1.7.0"
#endif

static char g_exe_dir[1024];
static char g_root[1024];
static char g_home[1024];
static char g_lingc[1024];

/* ------------------------------------------------------------------ 路径 */
static void find_self_dir(void) {
    char *p = _pgmptr;                   /* tcc/msvcrt：当前可执行文件路径 */
    if (!p) { g_exe_dir[0] = '.'; g_exe_dir[1] = 0; return; }
    snprintf(g_exe_dir, sizeof g_exe_dir, "%s", p);
    char *s = strrchr(g_exe_dir, '\\');
    if (!s) s = strrchr(g_exe_dir, '/');
    if (s) *s = 0;
}

static int file_exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}
static int dir_exists(const char *p) {
    char buf[1100];
    snprintf(buf, sizeof buf, "%s\\nul.d", p);
    (void)buf;
    return _access(p, 0) == 0;
}

/* 从 exe 位置往上找 rt/：发行包里是 <根>\bin\ling.exe + <根>\rt */
static void find_layout(void) {
    find_self_dir();
    snprintf(g_root, sizeof g_root, "%s", g_exe_dir);
    char cand[1200];
    /* exe 所在目录、其父目录、再上一级，看谁下面有 rt/ */
    const char *suffix = "\\..";
    char base[1024];
    snprintf(base, sizeof base, "%s", g_exe_dir);
    for (int up = 0; up < 3; up++) {
        snprintf(cand, sizeof cand, "%s\\rt", base);
        if (_access(cand, 0) == 0) { snprintf(g_root, sizeof g_root, "%s", base); break; }
        char *s = strrchr(base, '\\');
        if (!s) break;
        *s = 0;
    }
    (void)suffix;

    const char *env = getenv("LING_HOME");
    if (env && _access(env, 0) == 0) snprintf(g_home, sizeof g_home, "%s", env);
    else snprintf(g_home, sizeof g_home, "%s\\rt", g_root);

    /* lingc：exe 同目录 → <根>\bin → <根>\build → <根> */
    const char *cands[] = { "%s\\lingc.exe", "%s\\..\\bin\\lingc.exe", "%s\\..\\build\\lingc.exe",
                            "%s\\build\\lingc.exe", "%s\\..\\..\\build\\lingc.exe" };
    g_lingc[0] = 0;
    for (int i = 0; i < 5; i++) {
        snprintf(cand, sizeof cand, cands[i], g_exe_dir);
        if (file_exists(cand)) { snprintf(g_lingc, sizeof g_lingc, "%s", cand); break; }
    }
    _putenv_s("LING_HOME", g_home);      /* 编译器自己会读它找 rt/ */
}

/* ------------------------------------------------------------------ 执行 */
static int abi_of(const char *target) {
    if (!strcmp(target, "darwin")) return ABI_DARWIN;
    if (!strcmp(target, "freebsd")) return ABI_BSD;
    if (!strcmp(target, "wrenos")) return ABI_WRENOS;
    return ABI_LINUX;                    /* linux / android / windows(走 PE 分支) */
}

static void temp_path(char *out, size_t n, const char *suffix) {
    char tmp[512];
    const char *t = getenv("TEMP");
    if (!t) t = getenv("TMP");
    if (!t) t = ".";
    snprintf(tmp, sizeof tmp, "%s", t);
    snprintf(out, n, "%s\\ling-%u-%u%s", tmp, (unsigned)_getpid(), (unsigned)(g_insn & 0xFFFF), suffix);
}

/* cmd 的经典陷阱：`cmd /c "C:\x.exe" -a -b` 会把第一对引号当命令本身剥掉。
   整个命令行再包一层引号才能正常传参 —— 否则报
   "The filename, directory name, or volume label syntax is incorrect." */
static int syscmd(const char *cmd) {
    char w[9000];
    snprintf(w, sizeof w, "\"%s\"", cmd);
    return system(w);
}

static int compile(const char *src, const char *out, const char *target, int verbose) {
    char cmd[4096];
    snprintf(cmd, sizeof cmd, "\"%s\" -t %s -o \"%s\" \"%s\"", g_lingc, target, out, src);
    if (getenv("LING_DEBUG")) fprintf(stderr, "[cmd] %s
", cmd);
    int rc = syscmd(cmd);
    if (rc != 0 && verbose) fprintf(stderr, "lingc 返回 %d\n", rc);
    return rc;
}

/* ------------------------------------------------------------------ 子命令 */
static int cmd_targets(void) {
    char cmd[2048];
    snprintf(cmd, sizeof cmd, "\"%s\" --targets", g_lingc);
    return system(cmd);
}
static int cmd_version(void) {
    char cmd[2048];
    snprintf(cmd, sizeof cmd, "\"%s\" --version", g_lingc);
    return system(cmd);
}
static int cmd_enc(void) {
    char cmd[2048];
    snprintf(cmd, sizeof cmd, "\"%s\" --dump-enc", g_lingc);
    return system(cmd);
}

static int cmd_build(int argc, char **argv) {
    char cmd[8192], line[9000];
    snprintf(cmd, sizeof cmd, "\"%s\"", g_lingc);
    for (int i = 2; i < argc; i++) {
        snprintf(line, sizeof line, " \"%s\"", argv[i]);
        strncat(cmd, line, sizeof cmd - strlen(cmd) - 1);
    }
    return system(cmd);
}

static int cmd_run(const char *src, int argc, char **argv, const char *target) {
    char out[1024];
    temp_path(out, sizeof out, ".elf");
    int rc = compile(src, out, target, 1);
    if (rc != 0) { remove(out); return rc; }
    /* 端到端跑一遍：程序自己的 argv[0] = 源文件名 */
    char **pargv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    int n = 0;
    pargv[n++] = (char *)src;
    for (int i = 0; i < argc; i++) pargv[n++] = argv[i];
    int code = a64vm_run(out, n, pargv, NULL, 0, abi_of(target), 2000000000ull, 0);
    free(pargv);
    remove(out);
    return code;
}

/* 直接跑一个已有的产物：不调用 lingc、不重编，只把字节交给 a64vm 的加载器。
   自举时（bootstrap/lingc.ling 编译自己）要反复运行「别人编出来的 ELF」，
   走 ling run 每跑一次都要重编一遍，慢在这；这条命令只读文件一次。
   容器由加载器按魔数认（ELF64 / Mach-O64 / PE），-t 只对 ELF 的 syscall 号表
   起提示作用（freebsd / wrenos），Mach-O / PE 各自强制自己的 ABI。 */
static int cmd_exec(int argc, char **argv) {
    const char *path = NULL, *target = "linux";
    char *progargs[128]; int npa = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--target")) {
            if (i + 1 < argc) target = argv[++i];
        } else if (!strncmp(argv[i], "-t=", 3)) target = argv[i] + 3;
        else if (!strncmp(argv[i], "--target=", 9)) target = argv[i] + 9;
        else if (!strcmp(argv[i], "--")) {
            /* 之后全是位置参数：产物还没给就先当产物，剩下的原样给程序 */
            for (i++; i < argc && npa < 128; i++) {
                if (!path) path = argv[i];
                else progargs[npa++] = argv[i];
            }
            break;
        }
        else if (!path && argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "ling: 未知选项 %s（ling x 只认 -t/--target 与 --）\n", argv[i]);
            return 2;
        }
        else if (!path) path = argv[i];
        else if (npa < 128) progargs[npa++] = argv[i];
    }
    if (!path) { fprintf(stderr, "ling: 用法 ling x <产物文件> [程序参数...]\n"); return 2; }
    {
        FILE *f = fopen(path, "rb");
        if (!f) { fprintf(stderr, "ling: 读不到产物 %s\n", path); return 1; }
        fclose(f);
    }
    /* argv[0] = 产物路径，与 cmd_run 里 argv[0] = 源文件名同一个约定 */
    char **pargv = (char **)calloc((size_t)npa + 2, sizeof(char *));
    if (!pargv) { fprintf(stderr, "ling: 内存不足\n"); return 1; }
    int n = 0;
    pargv[n++] = (char *)path;
    for (int i = 0; i < npa; i++) pargv[n++] = progargs[i];
    int code = a64vm_run(path, n, pargv, NULL, 0, abi_of(target), 2000000000ull, 0);
    free(pargv);
    return code;
}

/* 自检：跑 tests/*.ling 里凡是旁边有 .expect.txt 的，逐字比 */
static int cmd_test(void) {
    char dir[1200];
    snprintf(dir, sizeof dir, "%s\\tests", g_root);
    if (_access(dir, 0) != 0) {
        snprintf(dir, sizeof dir, "%s\\..\\tests", g_exe_dir);
        if (_access(dir, 0) != 0) {
            fprintf(stderr, "ling: 找不到 tests/ 目录（发行包里应带上）\n");
            return 1;
        }
    }
    char pat[1400];
    snprintf(pat, sizeof pat, "%s\\*.ling", dir);
    struct _finddata_t fd;
    intptr_t h = _findfirst(pat, &fd);
    if (h == -1) { fprintf(stderr, "ling: 没有测试文件\n"); return 1; }
    int ok = 0, bad = 0, skip = 0;
    do {
        char src[1400], exp[1400], out[1200];
        snprintf(src, sizeof src, "%s\\%s", dir, fd.name);
        snprintf(exp, sizeof exp, "%s\\%s", dir, fd.name);
        /* 把结尾的 .ling 换成 .expect.txt：不能只给 8 字节缓冲，否则被截成 ".expect" */
        char *dot = strrchr(exp, '.');
        if (dot) snprintf(dot, sizeof exp - (size_t)(dot - exp), ".expect.txt");
        if (_access(exp, 0) != 0) { skip++; continue; }
        temp_path(out, sizeof out, ".elf");
        if (compile(src, out, "linux", 0) != 0) { printf("  FAIL %-20s 编译失败\n", fd.name); bad++; continue; }
        /* 把程序输出重定向到临时文件后比对 */
        /* 有些用例要吃 stdin（input / gui_input / input_event）：旁边有 .stdin.txt 就喂进去 */
        u8 *sb = NULL; u64 slen = 0;
        {
            char sp[1400]; snprintf(sp, sizeof sp, "%s", src);
            char *d2 = strrchr(sp, '.');
            if (d2) snprintf(d2, sizeof sp - (size_t)(d2 - sp), ".stdin.txt");
            FILE *sf = fopen(sp, "rb");
            if (sf) {
                fseek(sf, 0, SEEK_END); long sz = ftell(sf); fseek(sf, 0, SEEK_SET);
                sb = (u8 *)malloc((size_t)sz ? (size_t)sz : 1);
                if (fread(sb, 1, (size_t)sz, sf) != (size_t)sz) { }
                slen = (u64)sz; fclose(sf);
            }
        }
        cap_begin();
        int code = a64vm_run(out, 1, (char *[]){ src }, sb, slen, ABI_LINUX, 2000000000ull, 0);
        free(sb);
        g_cap_on = 0;
        u64 glen = g_caplen;
        u8 *g = (u8 *)malloc((size_t)glen + 1);
        if (glen) memcpy(g, g_cap, (size_t)glen);
        g[glen] = 0;
        u64 wlen = 0; u8 *w = NULL; FILE *f;
        f = fopen(exp, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            w = (u8 *)malloc((size_t)sz + 1);
            if (fread(w, 1, (size_t)sz, f) != (size_t)sz) { }
            wlen = (u64)sz; w[sz] = 0; fclose(f);
        }
        int same = w && g && glen == wlen && memcmp(g, w, (size_t)glen) == 0;
        if (same) { printf("  OK   %-20s 输出逐字一致（退出码 %d）\n", fd.name, code); ok++; }
        else { printf("  FAIL %-20s 输出不一致（got %llu / want %llu 字节）\n", fd.name,
                      (unsigned long long)glen, (unsigned long long)wlen); bad++; }
        free(g); free(w);
        remove(out);
    } while (_findnext(h, &fd) == 0);
    _findclose(h);
    printf("\nSELFTEST: OK=%d FAIL=%d SKIP(无 expect)=%d\n", ok, bad, skip);
    return bad ? 1 : 0;
}

/* ------------------------------------------------------------------ REPL */
static const char *REPL_PRELUDE =
    "> io\n> str\n> mem\n> list\n> math\n> fs\n> args\n> time\n> rand\n> json\n"
    "> sort\n> map\n> utf8\n> path\n> bytes\n> test\n";

static int repl_run(const char *src_text) {
    char src[1024], out[1024];
    temp_path(src, sizeof src, ".ling");
    temp_path(out, sizeof out, ".elf");
    FILE *f = fopen(src, "wb");
    if (!f) return 1;
    fputs(REPL_PRELUDE, f);
    fputs("\n", f);
    fputs(src_text, f);
    fclose(f);
    int rc = compile(src, out, "linux", 1);
    if (rc == 0) rc = a64vm_run(out, 1, (char *[]){ src }, NULL, 0, ABI_LINUX, 2000000000ull, 0);
    remove(src); remove(out);
    return rc;
}

static int repl(void) {
    printf("翎 (Ling) " LING_VER " —— 交互式\n");
    printf("  表达式直接看结果；`! $ @ ? ~ * ^` 开头的行按语句执行。\n");
    printf("  以 : = > 开头进入多行模式（空行提交）。Ctrl-Z 退出。\n");
    char buf[8192]; size_t blen = 0; buf[0] = 0;
    int multiline = 0;
    char line[2048];
    for (;;) {
        printf("%s", blen ? "... " : ">>> ");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) { printf("\n"); return 0; }
        size_t n = strlen(line);
        /* 从文件或管道喂进来时，第一行前面可能带 UTF-8 BOM：剥掉，不然会被当成命名 */
        if (!blen && n >= 3 && (u8)line[0] == 0xEF && (u8)line[1] == 0xBB && (u8)line[2] == 0xBF) {
            memmove(line, line + 3, n - 2);
            n -= 3;
        }
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!strcmp(line, ".exit") || !strcmp(line, ".quit")) return 0;
        if (!n) {
            if (!blen) continue;
            buf[blen] = 0;
            int rc = repl_run(buf);
            if (rc) fprintf(stderr, "（退出码 %d）\n", rc);
            blen = 0; buf[0] = 0; multiline = 0;
            continue;
        }
        /* 首行以 : = > 开头 → 多行模式 */
        const char *p = line; while (*p == ' ' || *p == '\t') p++;
        if (!blen && (*p == ':' || *p == '=' || *p == '>')) multiline = 1;
        if (blen + n + 2 < sizeof buf) { memcpy(buf + blen, line, n); blen += n; buf[blen++] = '\n'; buf[blen] = 0; }
        if (multiline) continue;
        /* 单行：语句原样放进 main；表达式包成 io.println(...) */
        {
            char prog[9000];
            const char *m = line; while (*m == ' ' || *m == '\t') m++;
            int is_stmt = (*m == '!' || *m == '$' || *m == '@' || *m == '?' || *m == '\\'
                           || *m == '~' || *m == '*' || *m == '^');
            if (is_stmt) snprintf(prog, sizeof prog, "= main() int\n  %s\n  ^ 0\n", m);
            else snprintf(prog, sizeof prog, "= main() int\n  ! io.println(%s)\n  ^ 0\n", m);
            int rc = repl_run(prog);
            if (rc) fprintf(stderr, "（退出码 %d）\n", rc);
        }
        blen = 0; buf[0] = 0;
    }
}

/* ------------------------------------------------------------------ main */
static void usage(void) {
    printf("用法: ling [选项] [文件.ling] [参数...]\n\n");
    printf("  ling                    交互式（REPL）\n");
    printf("  ling 文件.ling          编译并运行（等同 ling run）\n");
    printf("  ling run 文件.ling [-t 目标] [-- 程序参数...]\n");
    printf("  ling build 文件.ling [-t 目标] [-o 产物]\n");
    printf("  ling x 产物 [-t 目标] [参数...]   直接执行已有产物（ELF64/Mach-O64/PE，不重编）\n");
    printf("  ling targets            列出可编目标\n");
    printf("  ling test               自检（跑已知答案语料）\n");
    printf("  ling enc                打印机器码编码表\n");
    printf("  ling version            版本\n");
}

int main(int argc, char **argv) {
    _putenv_s("LING_QUIET", "1");
    find_layout();
    if (argc < 2) {
        if (!g_lingc[0]) {
            fprintf(stderr, "ling: 找不到 lingc.exe（应与 ling.exe 同在 bin\\ 下）\n");
            return 1;
        }
        return repl();
    }

    const char *c = argv[1];
    /* x 只走内嵌解释器，一个字节都不编译 —— 没有 lingc.exe 也该能跑产物 */
    if (!strcmp(c, "x") || !strcmp(c, "exec")) return cmd_exec(argc, argv);
    if (!g_lingc[0]) {
        fprintf(stderr, "ling: 找不到 lingc.exe（应与 ling.exe 同在 bin\\ 下）\n");
        return 1;
    }
    if (!strcmp(c, "-h") || !strcmp(c, "--help") || !strcmp(c, "help")) { usage(); return 0; }
    if (!strcmp(c, "-V") || !strcmp(c, "--version") || !strcmp(c, "version")) return cmd_version();
    if (!strcmp(c, "targets")) return cmd_targets();
    if (!strcmp(c, "enc")) return cmd_enc();
    if (!strcmp(c, "test")) return cmd_test();
    if (!strcmp(c, "build")) return cmd_build(argc, argv);

    const char *src = NULL, *target = "linux";
    char *progargs[64]; int npa = 0;
    int i = 1;
    if (!strcmp(c, "run")) i = 2;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--target")) {
            if (i + 1 < argc) target = argv[++i];
        } else if (!strncmp(argv[i], "-t=", 3)) target = argv[i] + 3;
        else if (!strncmp(argv[i], "--target=", 9)) target = argv[i] + 9;
        else if (!strcmp(argv[i], "--")) { for (i++; i < argc && npa < 64; i++) progargs[npa++] = argv[i]; break; }
        else if (!src) src = argv[i];
        else if (npa < 64) progargs[npa++] = argv[i];
    }
    if (!src) { usage(); return 2; }
    if (_access(src, 0) != 0) { fprintf(stderr, "ling: 找不到文件 %s\n", src); return 1; }
    return cmd_run(src, npa, progargs, target);
}
