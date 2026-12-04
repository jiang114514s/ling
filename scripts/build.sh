#!/bin/sh
# build.sh — 编译翎编译器 + 跑机器码编码对照（编码不一致就不许继续）
#
# 共享存储没有执行位：$R/build/lingc 可能编得出来但跑不了。所以这里编完先
# 真跑一次 --version 探一下，跑不了就再往可执行目录（/tmp/ling-build 等）编一份，
# 其余脚本靠 scripts/lingc_path.sh 去找那个「真能跑」的。
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CC=${CC:-gcc}
VER=$(cat "$R/VERSION" 2>/dev/null || echo 0.0.0-dev)
CFLAGS=${CFLAGS:--std=gnu11 -O2 -g -Wall -Wextra -Wno-misleading-indentation -Wno-unused-parameter}
mkdir -p "$R/build"
echo "[1/4] 编译 lingc v$VER"
$CC $CFLAGS -DLING_VERSION_STR=\"$VER\" -o "$R/build/lingc" "$R/src/lingc.c"
LINGC=""
if "$R/build/lingc" --version >/dev/null 2>&1; then
    LINGC="$R/build/lingc"
else
    echo "      （$R/build 所在存储不能执行文件，改装到备用目录）"
    for d in "${TMPDIR:-/tmp}/ling-build" "$HOME/.ling/build"; do
        mkdir -p "$d" 2>/dev/null || continue
        if $CC $CFLAGS -DLING_VERSION_STR=\"$VER\" -o "$d/lingc" "$R/src/lingc.c" 2>/dev/null && "$d/lingc" --version >/dev/null 2>&1; then
            LINGC="$d/lingc"; echo "      备用构建目录：$d"; break
        fi
    done
fi
[ -n "$LINGC" ] || { echo "BUILD=FAIL 找不到能执行 lingc 的位置（可以 sh scripts/install.sh 装到 /usr/local/bin）"; exit 1; }
echo "[2/4] 编码器对照 GNU as"
if command -v aarch64-none-elf-as >/dev/null 2>&1; then
    python3 "$R/tools/enc_check.py" "$LINGC"
else
    echo "      跳过（没有 aarch64-none-elf-as）"
fi
echo "[3/4] 后端接口契约"
python3 "$R/tools/api_check.py"
echo "[4/4] 记录可用路径"
{
    echo "export LINGC=$LINGC"
    echo "export LING_HOME=$R/rt"
    echo "export BUILD_DIR=$(dirname "$LINGC")"
} > "$R/build/lingenv"
echo "BUILD=PASS  lingc 在 $LINGC"
echo "  用之前先：export LINGC=$LINGC LING_HOME=$R/rt"
