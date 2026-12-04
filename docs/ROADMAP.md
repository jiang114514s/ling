# 还没做的事（以及为什么）

写「已完成」很容易，写「没做什么」才有用。以下都是**当前明确不成立**的部分。

## 语言
* **自举**：编译器目前是 C 写的，要把它换成翎自己写的（`bootstrap/lingc.ling`）。
  **当前实测状态（重测于 2026-12，`bootstrap/run.sh` 的 26 条用例逐条重跑）**：
  **26/26 全部通过** —— 同一份源码，宿主编译器与自举编译器编出来的产物退出码一致
  （`lit42` 42、`fib` 55、`loop` 45、`struct_dead_branch` 33 ……）。
  这条判定现在是可复现的，判据有两层：
  1. `tools/extract_cases.py` 把 `bootstrap/run.sh` 里内联的 26 条用例抽成 `.ling` 文件；
  2. `tools/a64check.py --bootstrap build/cases_run/*.ling` 把两边产物都丢进
     `tools/a64run.py`（只认 lingc 生成形状的迷你 AArch64 解释器）跑，比退出码。
     这台机器是 x86-64 Windows，**没有 ARM 硬件也没有 qemu**，整条判定照样跑。
  另外 `lit42` 做到了**指令级**：自举产物 text 段 17 条指令（68 字节）与手算的
  oracle 逐字节相同（`0x94000003` … `0xD65F03C0`）。
  **注意两点别混**：
  * 之前 ROADMAP 这里写的是「26 条失败、产物一律 182 退出」—— 那是一次**测量失效**
    （旧 `build/lingc` 编出来的 boot3 与源码不同源），不是代码状态。现在以可复现的
    差分结果为准。
  * 「26 条通过」不等于「自举成了」。自举编译器仍只吃引线语法、`> 引入` 只跳行不
    链接、不支持下标/`* k in`/链式属性/`str` 拼接/`cast`，所以**它编不了自己**。
    真正的不动点（自己编自己、两版产物逐字节一致）仍然没到。
* **泛型 / 容器**：`list` 只存 64 位字（`int` 与指针塞同一个槽），没有 `Vec<T>` 这种
  带类型参数的容器。**已有**的是 `map`（`rt/common/map.ling`，int 键哈希表）与
  `dyn`（`dyn.Vec` / `dyn.Text` 两个具体容器）。缺的是「元素语义由类型系统保证」这一层。
* **字符串插值、结构体字面量**：`"x={v}"` 的插值**没做**（`{ }` 原样保留，给以后留位）；
  数组/切片字面量 `[1,2,3]` 有；结构体字面量 `Point{1,2}` 没有 —— 目前写法是
  `alloc(Point)` + 逐字段赋值。
* **联合 / 枚举**：没有。现在靠 `kind: int` 字段手写（见 `examples/shapes.ling`）。
* **模式匹配 / match**：没有，只有 `if/elif` 链。
* **多返回值、元组**：没有。
* **异常/错误传播（`!`、`try`）**：没有。错误一律是负数或 `null`，靠 `assert` 兜。
* **接口 / traits**：没有。但**方法语法有** —— v1.1.0 起支持 UFCS（`x.f(a)` 转成
  `归属模块.f(x, a)`，按接收者类型找模块，见 SPEC「UFCS」一节），属性 `s.len`、
  `s.cap`、`s.data` 则是编译器特判。
* 聚合类型不能当返回值；形参里聚合是传引用（有意为之，但值得在 SPEC 里更醒目）。
* `defer` 目前只支持「调用」和「赋值」两种语句，不可以在 defer 里 `return`/声明变量。

## 后端
* **只有 AArch64 一个指令集**。x86-64 / RISC-V 后端没有；代码生成器与指令编码器
  要重写一整块，这是自举之外最大的一笔。
* 生成的代码**没有指令级优化**：表达式走栈、每条赋值都读写内存、常量都走 `movabs`。
  下一轮最小优化（临时值留寄存器、peephole、常量合并）还能再砍一半。
* ~~死代码不消除~~ **已做（保守引用剔除）**：两趟生成，第一趟静默记引用，第二趟只落被引用的函数；
  `hello` 的 text 19992→9600。没做的是**可达性闭包**（被一个自身已死的函数引用到仍然会保留），
  以及把 `ling_deps()` 的指纹表也做去重。`--no-dce` 保留全量行为，两者输出逐字相同（回归比着）。
* ~~**Mach-O 的 ad-hoc 代码签名不符合规范**~~ **已修（2026-12）**。`write_macho()` 按
  `cs_blobs.h` 重写了签名段：SuperBlob 魔数 `0xFADE0CC0` + count=1 + 索引项；
  CodeDirectory 用 `0xFADE0C02` / version `0x20400` / u32-u8 **紧排**的 88 字节头 /
  `flags=CS_ADHOC` / `hashSize=32` / `hashType=2` / `pageSize=log2(16 KiB)=14`；
  代码槽按**线性**编号；CDHash 落在特殊槽 -1；每页 SHA-256 按整页补 0 计算并真正落盘；
  另补出 `__LINKEDIT` 段承载签名。顺带修了两个更底层的问题：`sha256_final` 的补长公式
  （原来只有长度 %64==0 时才等于标准 SHA-256）和摘要输出的字节序（原来每个 4 字节字被
  反序）。`LC_UNIXTHREAD` 的 `count` 改为 68（单位是 32 位字），pc 移回下标 32
  （原来写进的是 sp）。判据：`tools/macho_sign_check.py` 按规范逐字段回读，并用 hashlib
  重算页哈希与 CDHash —— 当前 34 个 darwin 产物全部通过（`scripts/check_win.ps1` 第 ④ 关）。
  **仍未在 Apple Silicon 真机验过**：结构正确不等于内核接受。
* **PE / Windows-ARM64**：容器（PE32+ + 3 节 + kernel32 导入表 + IAT 跳板）与
  子系统字段（`IMAGE_SUBSYSTEM_WINDOWS_CUI`）都已写出，导入 5 个函数；`rt/windows/sys.ling`
  把 21 条契约全实现了，但 `read_file` / `open` / `close` 等**如实返回 -1**（不是假装成功），
  所以 `fs` 在 WoA 上等于不可用。真机从未验证。
* **Darwin 的动态链接**：静态直连系统调用的路子在新版 macOS 上勉强能用，
  但真正常用的库调用需要链接器与 stub，没做。
* 没做 `--emit-asm`（先出可读汇编再自汇编）—— 目前只有 `--dump-enc` 用于编码器自测。

## 工具链与库
* 没有调试信息（DWARF）、没有 `-g`；栈溢出/越界只能靠打印。
* **没有工程描述文件**：包管理是有的（包 = 一个目录 + `pkg.info`；`ling install` /
  `ling list` / `ling deps` 都在 `bin/ling` 里，依赖指纹会烘进产物），但没有 lockfile、
  registry、版本求解，也没有「一个仓库多个可执行」的构建描述。
* 标准库还缺：`printf` 风格格式化、时间历（现在只有单调毫秒）。JSON/哈希表/随机数/
  命令行参数/环境变量/文件已经在了。
* ~~终端控制（`tty`）~~ 已做：`rt/common/tty.ling`，光标/清屏/样式/8色+256色+真彩/
  窗口标题/响铃，外加 `wrap()` 省得手动复位。
* ~~路径 glob（`glob`）~~ 已做：`rt/common/glob.ling`，`*` `?` `[abc]` `[a-z]` `[!abc]`，
  区分跨分隔符（`match`）与不跨（`match_path`），双指针回溯、无指数爆炸。
* ~~错误码到文本（`errno`）~~ 已做：`rt/common/errno.ling`，Linux errno 全表 + 常用常量。
* **正则**：仍未做。写了半版回溯实现（`rt/common/rx.ling`，约 200 行）后删掉了 ——
  它不在自举的关键路径上，而正确实现要处理 `{n,m}` 计数、组捕获、分支优先级，
  是半个引擎；宁可等有真实用例（比如日志解析）再做，也不放个半成品进运行时。
* `sys` 后端里 WrenOS 的 `spawn/fork/wait/kill/signal` 已经接好，
  但翎层还没有「并发/多进程」的惯用法示例（跑通需要内核侧配合镜像装载）。
* 一致性比对：`tests/run.sh` 会把 `tests/*.ling` **和** `examples/*.ling` 里凡是
  旁边有 `.expect.txt` 的逐个跑起来逐字比（`tests/run.sh:51`）；WrenOS 与 Linux 的
  跨系统比对目前是三个程序（`scripts/release.sh:42`：`tests/suite.ling`、
  `examples/tour_cn.ling`、`examples/tour_lead.ling`），其余示例只保证「六个目标都能编
  出来且容器结构合法」。这台机器上另一半用 `tools/a64check.py --corpus` 补（解释器执行、
  与 `.expect.txt` 逐字比）。

## 验证的诚实边界
* **真跑过**：WrenOS（QEMU，EL0）、Linux、Android（本机 Android 13 内核）。
* **结构校验过**：FreeBSD(ELF)、Darwin(Mach-O)、Windows(PE) —— 用 `tools/bin_check.py`
  按各自规范解析回读，检查段/节对齐、入口可执行、导入表完整；不等于能在真机运行。
  Darwin 的代码签名单列：`tools/macho_sign_check.py` 按 `cs_blobs.h` 校验 SuperBlob /
  CodeDirectory / 分页哈希（页哈希与 CDHash 用 hashlib 独立重算），当前 34 个 darwin
  产物全部通过；**但"结构合规"仍不等于"Apple Silicon 内核接受"**，真机验证还没做。
* **机器码正确性**：`tools/enc_check.py` 拿 GNU as 当裁判逐位核对 46 条编码。