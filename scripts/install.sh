#!/bin/sh
# install.sh — 把 lingc / ling 装到 PATH，标准库仍指向源码目录。
#
# 为什么要单独装：手机共享存储（Settings → Mount External Folders 挂进来的
# /var/minis/mounts/语言）不带执行位，源码放那儿没问题，二进制在那儿跑不了。
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN=${BIN:-/usr/local/bin}
mkdir -p "$BIN"
VER=$(cat "$R/VERSION" 2>/dev/null || echo 0.0.0-dev)
echo "[1/2] 编译 lingc v$VER -> $BIN/lingc"
gcc -std=gnu11 -O2 -g -Wall -Wextra -Wno-misleading-indentation -Wno-unused-parameter \
    -DLING_VERSION_STR=\"$VER\" -o "$BIN/lingc" "$R/src/lingc.c"
echo "[2/2] 安装 ling 包装脚本 -> $BIN/ling（LING_HOME 默认 $R/rt）"
OUT="$BIN/ling"
printf '%s\n' '#!/bin/sh' \
              "export LING_HOME=\${LING_HOME:-$R/rt}" \
              "exec sh $R/bin/ling \"\$@\"" > "$OUT"
chmod 755 "$OUT" "$BIN/lingc"
"$BIN/lingc" --version
echo "INSTALL=PASS  试一下：ling run $R/examples/hello.ling"
