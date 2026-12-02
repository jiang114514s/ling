# 翎 (Ling) v1.3.0 发布说明

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.3.0-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.3.0/bin:$PATH LING_HOME=$PWD/ling-v1.3.0/rt
ling run ling-v1.3.0/examples/hello.ling
```

## v1.3.0 — 2026-09-17 「文本按字符看」

**新增**
- **`utf8` 库**：中文优先的语言不能只会按字节数文本。`str` 保持"一串字节"的原教旨
  （`.len` 是字节数、`s[i]` 是字节、无隐藏分配），字符视角做成显式一层：
  - `utf8.chars(s)` 字符数（码点）、`utf8.char_at(s,i)` 码点值、`utf8.chr(cp)` 反向构造
  - `utf8.char_slice(s,from,to)` / `first` / `last` / `nth` —— **按字符切，不会把汉字劈成半个**
  - `utf8.byte_of_char` / `utf8.char_index` —— 字节偏移 ↔ 字符序号互转
  - `utf8.words(s)` 按空白分词（认全角空格 U+3000）、`utf8.word_at(l,i)` 取词
  - `utf8.width(s)` 显示宽度（汉字 2 列）、`utf8.pad_width(s,w)` **终端表格对齐**
  - `utf8.is_ascii` / `utf8.seq_len` / `utf8.encode`
  - 越界一律钳到边界（`char_slice(-3,999)` = 整串，`nth(999)` = 空串，`char_at(999)` = -1），
    文本处理里越界太常见，不该让调用方每次先判边界。
- `tests/utf8.ling`（38 行逐字基线，6 目标编译）+ `tests/surface.ling` 点全 API。

**修正**
- **UTF-8 BOM 会让首行关键字粘成 `\ufeff引入`**（Windows 记事本默认写 BOM，而我们有 `windows` 目标）
  → 报「看到 '\ufeff引入'」这种莫名其妙的错。现在词法器开头跳过 BOM。
- `docs/TUTORIAL.md` 第 4 课补"字符视角"一节：明确 `.len` 是字节数，
  以及**对齐中文表格必须用 `utf8.pad_width` 而不是 `str.pad`**（后者按字节补，汉字一补就歪）。

---

