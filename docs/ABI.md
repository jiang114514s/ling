# 系统适配层 (ABI) — 翎怎么在六个不同的系统上落地

一句话：**「系统调用约定」和「可执行文件容器」是两个正交维度**，
适配一个新系统 = 在 `src/lingc.c` 的目标表里加一行 + 写一个 `rt/<系统>/sys.ling`。

```c
static const Target g_targets[] = {
  /* name      rt 后端      abi          container   base          heap    页上限 紧排 参数 exit号 */
  /* （真实结构体还有 abi_name / os_label 两个字符串字段，决定"打印时叫什么"；这里为版面省略） */
  { "wrenos",  "wrenos",    ABIR_WREN,   CONT_ELF,   0x400000ull,   16*1024,   64,  1,  3,    2 },
  { "linux",   "linux",     ABIR_LINUX,  CONT_ELF,   0x400000ull,  256*1024,    0,  0,  6,   94 },
  { "android", "linux",     ABIR_LINUX,  CONT_ELF,   0x400000ull,  256*1024,    0,  0,  6,   94 },
  { "freebsd", "freebsd",   ABIR_BSD,    CONT_ELF,   0x400000ull,  256*1024,    0,  0,  6,    1 },
  { "darwin",  "darwin",    ABIR_DARWIN, CONT_MACHO, 0x100000000ull,256*1024,   0,  0,  6,    1 },
  { "windows", "windows",   ABIR_LINUX,  CONT_PE,    0x140000000ull,256*1024,   0,  0,  6,    0 },
};
```

所有差异都收敛在 `emit_svc()`、`gen_start()`、`layout()`、三个容器写出器和
`rt/<系统>/sys.ling` 里；上层的 `io.print` / `mem.alloc` 在六个目标上是同一份翎代码。

---

## 1. WrenOS（自研微内核，AArch64 EL0）— 已真机（QEMU）验证

来自内核源码 `core/usermode.hpp` / `core/task.cpp` 的硬约束，编译器与运行时逐条照做：

| 内核事实 | 翎的应对 |
|---|---|
| `svc #imm16`，**imm 就是系统调用号**，参数 x0..x2，返回 x0 | `emit_svc()` 对 `ABIR_WREN` 直接 `svc #nr`；`sys_raw` 超过 3 个参数在编译期就拒绝 |
| 号表：`WRITE=0 YIELD=1 EXIT=2 GETPID=3 READ=4 SPAWN=5 FORK=6 WAIT=7 KILL=8 SIGNAL=9 SIGRETURN=10` | `rt/wrenos/sys.ling` 里逐项命名成 `let` 常量 |
| `SYS_WRITE(msg)` 吃 **NUL 结尾 C 串**，内核缓冲 `buf[128]`，超了会截断 | 运行时 `write()` 把任意字节区间**切成 ≤127 字节的块**，逐块经 `stage` 缓冲补 NUL 再陷入 |
| 映像最多 `kMaxImageFrames = 64` 页（text+rodata+data+bss 全部计入） | 链接阶段统计映射页数，超过 64 **直接报错**并提示调小 `--heap`；默认语言堆 16 KiB |
| 用户栈只有 **1 页 4 KiB**（`kUserStackVa=0x1000000`） | 每个函数的栈帧都算得出来，`-v` 打印；超过 3200 字节时编译器给警告 |
| EL0 没有 `mmap/brk` | 语言堆从设计之初就是 `.bss` 上的一块静态区 + 自研分配器（这反而是六个系统里最严的约束，别的系统照用不误） |
| 只读段会被页缓存共享、可写段私有 | 输出三个 `PT_LOAD`：`R+X` text、`R` rodata、`R+W` data+bss，权限与内核的 `PF_X/PF_W` 判定对齐 |
| 装载器按字节搬运段（不要求 `p_offset ≡ p_vaddr`） | `pack=1`：段紧排，省掉 4 KiB 对齐空洞，RAMFS 里的镜像更小 |

调用样例（`rt/wrenos/sys.ling` 里的真片段）：

```text
fn getpid() -> int  { return sys_raw(SYS_GETPID) }
fn spawn(path: str) -> int { return sys_raw(SYS_SPAWN, path.data) }   # .data 自带 NUL
```

实测（QEMU virt / cortex-a72 / 串口）：

```
[task] pid=5 image=ling entry=0x0000000000400000 segs=3 borrowed=0 cold_cached=5
[task] pid=5 running ling at EL0
你好，翎！
这段文字跑在 wrenos 上，进程号 5
[task] pid=5 exit code=0
```

## 2. Linux / Android（本机实测）

* `svc #0`，**x8 = 调用号**，参数 x0..x5，返回 x0；负返回值（`-errno`）表示出错。
* 号：`read=63 write=64 close=57 exit=94 sched_yield=124 openat=56 getpid=172
  clock_gettime=113 uname=160 nanosleep=35`，`AT_FDCWD=-100`。
  （`read` 在 aarch64 上是 **63**，不是 0 —— 0 是 `io_setup`。这个错在 v1.1.x 上真踩过：
  读文件恒返回 0 字节、追加变覆盖。以 `rt/linux/sys.ling` 的 `let NR_read` 为准。）
* 容器：静态 `ET_EXEC`，基址 0x400000，段按要求做页对齐（`p_offset ≡ p_vaddr (mod 4K)`）。
* **Android 与 Linux 共用同一个后端目录 `rt/linux/`**：系统调用 ABI 相同，差别只在
  `os_name()` 的标签、默认堆大小，以及「Android 上 `fork/exec` 受策略限制」这一事实
  （运行时如实返回 -1，不假装支持）。
* 实测环境就是这台手机的 Android 13 内核（`5.15.149-android13-8`，aarch64）。

## 3. FreeBSD

* 形状同 Linux（`svc #0` + x8），号表不同：
  `exit=1 read=3 write=4 close=6 getpid=20 sched_yield=333 openat=478 clock_gettime=532`。
* FreeBSD 的 `uname(3)` 不是系统调用（在 libc 里），所以 `sys.sysname()` 直接给常量串，
  注释里写清楚原因。
* 容器仍是 ELF64，与 Linux 同规则。产物通过 `bin_check.py` 的 ELF 规范校验。

## 4. Darwin（macOS / iOS，Apple Silicon）

* **调用约定两处不同**（编译器 `emit_svc()` 集中处理）：
  1. 调用号在 **x16**，陷入指令是 `svc #0x80`；
  2. 出错时**进位位置 1**、x0 是正的 errno。编译器补三条指令把它翻成 `-errno`，
     这样上层翎代码仍然统一是「负数=错」。
* 号：`exit=1 read=3 write=4 close=6 getpid=20 open=5 gettimeofday=116`。
  macOS 没有 `sched_yield` 系统调用 → `sys.yield()` 明确返回不支持。
* **容器是 Mach-O 64**，不是 ELF：
  * `mach_header_64`（MH_MAGIC_64 / CPU_TYPE_ARM64 / MH_EXECUTE）
  * `LC_SEGMENT_64 "__TEXT"`：`__text`、`__rodata`，`vmaddr=0x100000000`、`fileoff=0`，
    段内偏移一致，`__text` 前留出 `MACH_HDR_ROOM` 给头与加载命令
  * `LC_SEGMENT_64 "__DATA"`：`__data` + `__bss`（`S_ZEROFILL`，不占文件）
  * `LC_UNIXTHREAD`（`ARM_THREAD_STATE64`）：34 个 8 字节寄存器 = 272 字节，`count`
    字段按 **32 位字**计数 → 68；顺序是 `x[0..28] fp(29) lr(30) sp(31) pc(32) cpsr(33)`，
    入口写进 **pc（下标 32）**。写在下标 31 等于把入口塞进 sp（踩过，已修）。
  * `LC_SEGMENT_64 "__LINKEDIT"`：只装代码签名。codesign/AMFI 是从这一段找签名的，
    所以 `LC_CODE_SIGNATURE.dataoff` 必须落在它的 `[fileoff, fileoff+filesize)` 内，
    且该段满足 `vmaddr - fileoff ≡ 0 (mod 页)`（签名起点因此按整页对齐）
  * 段对齐用 16 KiB（arm64 页），满足 `addr - offset ≡ 0 (mod 页)`
* **ad-hoc 代码签名：按 `cs_blobs.h` 写出来了，并被结构校验器逐字段验过**：
  SuperBlob（`0xFADE0CC0`，count=1，索引 `type=CSSLOT_CODEDIRECTORY / offset=20`）→
  CodeDirectory（`0xFADE0C02`，version `0x20400`，u32-u8 **紧排** 88 字节头，
  `flags=CS_ADHOC`，`hashSize=32` / `hashType=2` / `pageSize=log2(16 KiB)=14`，
  代码槽线性，CDHash 在特殊槽 -1）→ 每页 SHA-256（整页补 0）。
  判据是 `tools/macho_sign_check.py`：按规范逐字段回读，并用 hashlib 独立重算页哈希与
  CDHash。**仍然没有在真机验过** —— 结构合规不等于 Apple Silicon 内核接受，别混为一谈。

## 5. Windows（ARM64 / WoA）

* Windows 不提供稳定的裸系统调用号（随版本漂移），所以**不走 `svc`**：
  翎的 Windows 后端用 `call_import("名字", 参数…)` 这个内建函数，
  编译器为每个导入项在 `.text` 里生成一段跳板：

  ```
  导入跳板 __imp_WriteFile:
      movabs x17, <IAT 槽地址>     ; 4 条 movz/movk，链接期回填绝对地址
      ldr    x17, [x17]
      br     x17
  ```

* **容器是 PE/COFF ARM64**：DOS 头 + `PE\0\0` + COFF(0xAA64) +
  `IMAGE_OPTIONAL_HEADER64`(240 字节，16 个数据目录) +
  `.text`(rx) `.rdata`(r) `.data`(rw) 三节 + 标准导入目录。
  目录项 `[1]` 指向导入描述符，ILT/IAT 都以 0 结尾，DLL 名 `KERNEL32.dll`。
* **已接了什么、没接什么**（别按「只接了 4 个函数」的老说法看）：`rt/windows/sys.ling`
  把 21 条契约（含 `read_stdin`）**全都实现**；`write` / `write_str` / `exit` /
  `getpid` / `read_stdin` 走导入表真干活，而 `read_file` / `open` / `close` / `uname`
  等**如实返回 -1**（不假装成功）—— 所以 `fs` 在 WoA 上等于不可用。真机从未验证。
* 不开 `DYNAMIC_BASE`，因此不需要基址重定位表 —— 翎生成的本来就是固定地址映像，
  `movabs` 里烘的是绝对地址。
* `rt/windows/sys.ling`：`GetStdHandle(-11/-12)`、`WriteFile`、`ExitProcess`、
  `GetCurrentProcessId`；`read_file`（要 `CreateFileW` + UTF-16 转换）等尚未接，如实返回不支持。

## 6. 跨系统一致性怎么保证

* `tests/suite.ling` 是一致性回归套件：算术、优先级、短路、字符串、切片、结构体、
  函数指针排序、堆分配回收、defer 顺序、诊断信息 —— **不含任何系统相关值**
  （pid、时钟、地址都不打印），因此六个目标上跑出来的字节流应当完全相同。
* Linux/Android 侧由 `tests/run.sh` 跑并和 `tests/suite.expect.txt` 逐字 diff。
* WrenOS 侧由 `scripts/cross_check.sh` 在 QEMU 里跑（独占模式：开机表里只留这支翎程序，
  串口里就没有别的任务的输出），用 `@@LING-BEGIN@@/@@LING-END@@` 两个哨兵截出用户输出，
  去掉内核串口的 `\r` 之后与 Linux 侧 diff。
* `examples/clock.ling` 是**故意**打印系统差异的探针（os_kind / pid / sysname / uptime / 堆）。
