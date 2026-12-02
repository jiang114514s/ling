# 翎 (Ling) v1.1.5 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.1.5-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.1.5/bin:$PATH LING_HOME=$PWD/ling-v1.1.5/rt
ling run ling-v1.1.5/examples/hello.ling
```

## v1.1.5 — 2026-09-16 「工具也能在共享存储上跑」

**修正**
- `tools/fuzz_syntax.py` / `tools/doc_check.py` 找 lingc 的方式与 shell 侧统一：
  环境 LINGC → `build/lingc`（开发态）→ `bin/lingc`（发行包）→ `/usr/local/bin/lingc`，
  每个候选**真跑一次 `--version`** 判定（共享存储的 `-x` 会骗人）。
- `scripts/install.sh` 编译时带上 `-DLING_VERSION_STR`（之前装出来的 lingc 报 0.0.0-dev）。
- 交付副本里的陈旧 `build/lingc` 会骗过探测：sync 时排除，探测失败自动回落。

---

