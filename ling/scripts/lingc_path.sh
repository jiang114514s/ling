#!/bin/sh
# lingc_path.sh — 挑一个「确实能执行」的 lingc，并导出可写的 BUILD_DIR。
#
# 为什么要这么绕：手机共享存储（Settings → Mount External Folders 挂进来的
# /var/minis/mounts/…）没有执行位，`-x` 判定过了也 exec 不了。所以这里用
# 真跑一次 --version 来判定，而不是看权限位。
#
# 用法：R=<项目根> ; . scripts/lingc_path.sh   →  得到 $LINGC 与 $BUILD_DIR
CC=${CC:-gcc}
R=${R:?lingc_path.sh 需要调用方先设置 R}

lingc_usable() { [ -n "$1" ] && [ -f "$1" ] && "$1" --version >/dev/null 2>&1; }

pick_build_dir() {
    for d in "$R/build" "${TMPDIR:-/tmp}/ling-build" "$HOME/.ling/build"; do
        mkdir -p "$d" 2>/dev/null || continue
        printf 'int main(void){return 0;}\n' > "$d/.probe.c"
        if $CC -o "$d/.probe" "$d/.probe.c" >/dev/null 2>&1 && "$d/.probe" >/dev/null 2>&1; then
            rm -f "$d/.probe" "$d/.probe.c"
            echo "$d"
            return 0
        fi
        rm -f "$d/.probe" "$d/.probe.c"
    done
    return 1
}

# 1) 环境里已有能用的就用
if lingc_usable "${LINGC:-}"; then
    :
elif lingc_usable "$R/build/lingc"; then
    LINGC=$R/build/lingc
elif lingc_usable "$R/bin/lingc"; then          # 发行包形态：bin/lingc 就在旁边
    LINGC=$R/bin/lingc
elif lingc_usable /usr/local/bin/lingc; then
    LINGC=/usr/local/bin/lingc
else
    BUILD_DIR=$(pick_build_dir) || {
        echo "lingc_path: 找不到能执行 lingc 的目录（可试 sh scripts/install.sh 装到 /usr/local/bin）" >&2
        exit 1
    }
    V=$(cat "$R/VERSION" 2>/dev/null || echo 0.0.0-dev)
    $CC -std=gnu11 -O2 -DLING_VERSION_STR=\"$V\" -o "$BUILD_DIR/lingc" "$R/src/lingc.c" || {
        echo "lingc_path: 编译 lingc 失败" >&2; exit 1; }
    LINGC=$BUILD_DIR/lingc
fi
export LINGC
: "${BUILD_DIR:=$(dirname "$LINGC")}"
export BUILD_DIR
LING_HOME=${LING_HOME:-$R/rt}
export LING_HOME
