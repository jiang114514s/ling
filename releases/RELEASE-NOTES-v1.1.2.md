# 翎 (Ling) v1.1.2 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.1.2-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.1.2/bin:$PATH LING_HOME=$PWD/ling-v1.1.2/rt
ling run ling-v1.1.2/examples/hello.ling
```

## v1.1.2 — 2026-09-15 「文档也要能编译」

**新增**
- `tools/doc_check.py`：把 `docs/*.md`、`README`、`CHANGELOG` 里的每个翎代码块抽出来编译
  （顶格的 `fn/type/import` 提到顶层，语句塞进 `main`），**文档里的例子编不过就红**。
  当前覆盖 21 个代码块。已接进 `tests/run.sh`。
- `docs/GUIDE.md` 上手手册：三种安装方式、8 个常用配方、包管理、出软件版本流程、
  错误对照表（含"共享存储没有执行位"这类环境坑）、带新人的顺序。

**修正**
- 引用剔除会**清掉登记阶段打好的根**：`var f: *void = 某函数` 这类「全局初值取函数地址」
  在第二趟被跳过 → 「数据重定位引用了未生成字节的目标」。现在 reset 只清引用计数与边表，
  `live` 里的根保留。
- `ABI.md` / `SPEC.md` 里两处被误当成可编译代码的引用块（文件片段、EBNF）改为 `text` 标注；
  `TUTORIAL.md` 四处例子修正（`sizeof(Book)` 无类型、取重载地址要不重名包装、
  `defer` 例子缺 `var dtrace`、§15 测试例子缺 import 与 map 实例）。

---

