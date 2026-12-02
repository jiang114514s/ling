# 翎 (Ling) v1.1.3 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.1.3-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.1.3/bin:$PATH LING_HOME=$PWD/ling-v1.1.3/rt
ling run ling-v1.1.3/examples/hello.ling
```

## v1.1.3 — 2026-09-15 「模糊测试」

**新增**
- `tools/fuzz_syntax.py`（+ `ling fuzz [N]` / `tests/fuzz.sh`）：拿真实程序做变异喂编译器，
  要求「正常编过」或「带中文说明地拒绝」；段错误、卡住、静默接受都算编译器 bug。
  已接进 `tests/fuzz.sh` 与 `scripts/release.sh`。

**修正**（都是 fuzz 抓出来的）
- **空字符串字面量 `""` 让词法器返回 `text=NULL`**，`import ""` 一路把 NULL 传进 `strcmp`
  → 编译器段错误。现在空串也有合法缓冲；`import ""` 给出中文报错。
- 输入在 EOF 被截断（少括号/引号）时解析器可能读飞：`cur()/eat()/accept_tok()` 增加越界钳位，
  一律干净地报「意外到达文件末尾」类错误。
- 400 例变异复验：段错误 0、卡住 0、消息异常 0（顺带发现 `hello.ling`（只 print 一个空串）
  在 DCE 后 text 只有 592 字节）。

---

