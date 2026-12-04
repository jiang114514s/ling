# tests/ 的两类回归：逐字比对 vs 只编不跑

`tests/*.ling` 不是一种东西，是两种，别混：

## 一、逐字比对（.expect.txt 在旁边）

`tests/run.sh:51` 会把凡是旁边有 `<名字>.expect.txt` 的都跑起来，输出与期望值**逐字比**。
`examples/` 同理（`examples/*.expect.txt`）。

期望值都是**人在真机上核对过**的输出（Android 13 / aarch64 Linux），不是"跑一遍贴上去"。
新增或修改期望值时，务必说明是在什么系统上、凭什么判断这是对的结果。

> 例外，如实记一笔：`glob` / `errno` / `tty` 三个的 `.expect.txt` 是 2026-12 补的，
> 生成方式是「用 `tools/a64run.py` 跑一遍、把输出存下来」，**不是人工核对的新基线**。
> 它们属于"输出稳定、内容自解释"的测试（`glob` 逐行打 `ok …`、`errno` 打固定文案、
> `tty` 打固定转义序列），所以拿它当回归是合理的；但它们是**回归**而不是**真理**：
> 第一次在真机上跑时请顺手核一眼，确认与真机一致。

在没有 ARM 机器的机器上，这一半可以用 `tools/a64check.py --corpus` 复现：
它把产物丢进 `tools/a64run.py`（只认 lingc 生成形状的迷你 AArch64 解释器）跑，
再与 `.expect.txt` 逐字比。`scripts/check_win.ps1` 的第 ⑨ 关跑的就是它。

## 二、只编不跑（没有 expect，这是**故意**的）

| 文件 | 为什么不做逐字比对 |
|---|---|
| `surface.ling` | 它把教程里的 API 全点一遍，其中 `rand.*`（随机）、`map.*`（哈希值）输出**本来就不确定**；而且它只要**编译过**就完成了使命 —— 文档里的 API 名写错，这个文件先编不过。 |
| `ui.ling` / `ui_state.ling` / `tty.ling` 等 | `tty` 现在是逐字的（转义序列固定）；`ui*` 是逐字的（协议行固定）。真正只编不跑的只有 `surface.ling`。 |

所以 `tests/run.sh` 里「23 个 .ling / 19 个 expect」这个差不是漏了 4 个，
而是 `surface.ling` 天生比不了。谁要把随机数变成可比的，先给它一个可注入的种子接口。

## 三、诊断路径（编译期）

`tests/diag.sh` 专门测**编译失败**的路径（错误消息形状、`^` 指列、退出码）。
这一半不需要执行产物，所以在任何机器上都能跑；`scripts/check_win.ps1` 的第 ⑦ 关
（`tools/codegen_probe.py`）在本机覆盖了它的一部分。
