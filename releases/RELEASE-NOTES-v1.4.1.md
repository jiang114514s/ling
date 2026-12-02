# 翎 (Ling) v1.4.1 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.4.1-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.4.1/bin:$PATH LING_HOME=$PWD/ling-v1.4.1/rt
ling run ling-v1.4.1/examples/hello.ling
```

## v1.4.1 — 2026-09-18 「把『没有第二种语言』变成可自证的事」

**新增**
- `tools/prove_direct.sh`：自证编译链路里没有第二种语言 —— 把 `lingc` 单独拷进空目录，
  用 `env -i` 清空环境与 `PATH` 编译并运行，再走一遍 ELF/Mach-O/PE 四种容器，
  最后扫源码确认编译路径不 exec 任何外部程序（唯一那处 `fork+execl` 是 `--run`
  便利路径，exec 的是刚编出来的程序自己）。发布门禁已加入这一步。
- `docs/PIPELINE.md`：链路图、产物反汇编、编码对照的定位（GNU as 是**测试基准**、
  不是依赖）、以及诚实边界 —— 编译器的实现语言是 C，抹掉它的路叫自举。

**清理**
- 删掉仓库根目录的 `lingc.c`：那是 v1.0 的单文件快照（132KB），自 v1.0 之后编译器
  只在 `src/lingc.c`（现在 205KB）维护，留着只会让人对着两份编译器猜哪份是真的。

**整理**
- 外部文件夹 `/var/minis/mounts/语言/` 换成完整结构：`ling/`（全部源码与文档，
  含 docs/examples/tests/tools）+ `releases/`（各版本成品包）+ 顶层 README。

---

