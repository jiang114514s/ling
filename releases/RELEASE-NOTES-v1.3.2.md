# 翎 (Ling) v1.3.2 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.3.2-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.3.2/bin:$PATH LING_HOME=$PWD/ling-v1.3.2/rt
ling run ling-v1.3.2/examples/hello.ling
```

## v1.3.2 — 2026-09-18 「畸形输入也得给确定答案」

**修正**
- **残缺 UTF-8 在字符串末尾时会越界读堆**：`utf8.cp_at_byte` 只看首字节决定读几个字节，
  遇到「首字节说 3 字节、但后面只剩 2 字节」就多读一个字节（读到 NUL 之后去）。
  新增 `utf8.seq_at(s, i)`：实际能吃几个字节就吃几个（尾巴截断按剩余算，续字节不对按单字节算），
  `cp_at_byte` / `chars` / `char_index` / `byte_of_char` / `width` / `words` / `each` 全部改用它。
- 行为现在是**确定的**：`"\xe4\xbd"`（半个汉字）= 1 字符 1 列，`"\x80\x80\x80"` = 3 字符，
  `"a\xe4b"` 里那个孤立的 `0xE4` 算单字节。`tests/utf8_bad.ling` 把 18 行结果钉住。
- `utf8.each` 也进回归（回调式遍历，之前只有手工验证）。

**发布门禁**
- WrenOS(QEMU) 逐字比对从 1 个程序扩到 2 个：`tests/suite.ling` + `examples/tour_cn.ling`
  —— **中文形式在自研内核上跑，输出与 Linux 逐字一致**（EL0 用户态）。

---

