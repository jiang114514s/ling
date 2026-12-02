# 翎 (Ling) v1.7.0 发布说明

## 一句话
「翎程序能直接让手机干活」—— 新增 `手机` 模块，程序输出 `@@LING:` 指令行，
宿主（IDE / App）解析后用自己的权限执行；顺带让**中文模块名**（`> 手机`）可用。

## 新增
- `rt/common/手机.ling`：`吐司(文本)` / `通知(标题, 正文)` / `震动(毫秒)` / `复制(文本)`。
  实现是打印协议行（如 `@@LING:通知:标题|正文@@`），**不申请任何权限**，执行权在宿主。
- 中文模块名：`> 手机` 与 `> phone` 等价；词法器按字节判标识符，`>= 0x80` 都算标识符字符。
- 示例 `上手/10-手机指令.ling`；回归 `tests/phone_cmd.ling`（协议行逐字钉住）。
- 库 API 手册模块数 19 → 20（当时）。

## 没变的
语言语法、类型系统、后端与容器在这版**零变化**。v1.6.10 的 `io.read_line` /
`io.ask` / `io.ask_int` 与五后端 `read_stdin` 仍是最小可用输入能力。

## 已知边界（别当成已经做到）
- 手机协议只有宿主能执行；没有宿主时就是几行文本。
- Windows-ARM64 后端 `read_file`/`open`/`close` 仍如实返回 -1（`fs` 在 WoA 上不可用）。
- Mach-O 的 ad-hoc 签名当时还没写对（2026-12 才按 `cs_blobs.h` 重写，并补了
  `tools/macho_sign_check.py` 做结构校验；真机加载仍未验证）。
- 自举编译器仍只吃引线语法子集，`> 引入` 只跳行不链接。

获取与校验：
```sh
sha256sum -c SHA256SUMS.txt
tar xzf ling-v1.7.0-aarch64-linux.tar.gz
export PATH=$PWD/ling-v1.7.0/bin:$PATH LING_HOME=$PWD/ling-v1.7.0/rt
ling run ling-v1.7.0/examples/hello.ling
```