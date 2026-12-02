# 翎 (Ling) v1.3.3 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.3.3-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.3.3/bin:$PATH LING_HOME=$PWD/ling-v1.3.3/rt
ling run ling-v1.3.3/examples/hello.ling
```

## v1.3.3 — 2026-09-18 「边界探针补齐 26 条」

**测试**
- `tests/probe_cjk.sh` 从 21 条扩到 26 条，新增：
  全角括号当 `如果（…）` 的括号、字符串里含 `※`/`的`/`→`/半个 `「`、
  注释里有不闭合的 `「` 不影响下一行、全角句号 `。` 当语句分隔、`「a「b」` 的确定性收尾。

---

