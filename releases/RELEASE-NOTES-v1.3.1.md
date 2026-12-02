# 翎 (Ling) v1.3.1 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.3.1-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.3.1/bin:$PATH LING_HOME=$PWD/ling-v1.3.1/rt
ling run ling-v1.3.1/examples/hello.ling
```

## v1.3.1 — 2026-09-17 「中文路径与字符级示范」

**新增**
- `examples/中文词频.ling`：中文形式的实用示范（净化标点 → 分词 → 词频 → 排序 → 显示宽度对齐表格）。
  **文件本身是中文名**，用来钉住"工具链从编译器到打包全链路吃中文路径"这件事。
- `tests/run.sh` 的逐字比对扩展到 `examples/`：示例输出也进基线（含中文文件名那条）。

**修正**
- `utf8.width` 里套了 `char_index`，在循环里退化成 **O(n²)**（8000 字要两趟扫）。
  抽出 `utf8.cp_at_byte(s, off)` 直接从字节偏移解码点，`width`/`chars` 恢复成一遍 O(n)。
  代码注释里写明了"别用 `char_at(byte_of_char(...))` 那种两趟写法"。

---

