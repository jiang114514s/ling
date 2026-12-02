# 翎 (Ling) v1.1.4 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.1.4-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.1.4/bin:$PATH LING_HOME=$PWD/ling-v1.1.4/rt
ling run ling-v1.1.4/examples/hello.ling
```

## v1.1.4 — 2026-09-16 「字节比对立功」

**修正**
- v1.1.3 里给空字符串兜底的改法**多塞了一个字节**：所有字符串字面量的 tlen 整体 +1，
  输出里混进 0x00、内容错位（`tests/suite.expect.txt` 的逐字节比对当场抓住）。
  现在只给真正的空串兜底（合法指针 + tlen=0），非空串回到纯字节数。
- 教训写进代码注释：**给字符串补 NUL 只发生在 intern（只读段）那一步**，
  词法层的 token 永远是纯字节。

---

