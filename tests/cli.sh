#!/bin/sh
# cli.sh — 检查「出错时说的是人话」：越界、语言堆不够、断言失败三条诊断路径。
# 这些用例是故意要失败的，所以比对的是 stderr/stdout 文本而不是退出码为 0。
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
[ -f "$R/build/lingc" ] || sh "$R/scripts/build.sh"
. "$R/scripts/lingc_path.sh"
mkdir -p "$BUILD_DIR/cli"; fail=0
chk() {   # chk 名称 期望片段 程序文件
    name=$1; want=$2; src=$3
    out=$("$BUILD_DIR/cli/$name" 2>&1 || true)
    # set -e 下的坑：故意失败的程序放在 $() 里，dash 会把整条赋值当失败直接
    # 中止脚本（bash 不会）。POSIX 稳的写法是 || code=$?。
    code=0
    "$BUILD_DIR/cli/$name" >/dev/null 2>&1 || code=$?
    if echo "$out" | grep -q "$want"; then
        echo "PASS 诊断 $name（退出码 $code）：$(echo "$out" | head -1)"
    else
        echo "FAIL 诊断 $name：期望看到「$want」，实际是「$(echo "$out" | head -2 | tr '\n' ' ')」"; fail=$((fail+1))
    fi
}
cat > "$BUILD_DIR/cli/oob.ling" <<'LING'
import "io"
fn main() -> int {
    var s = slice(int, 4)
    io.println(s[9])
    return 0
}
LING
cat > "$BUILD_DIR/cli/oom.ling" <<'LING'
import "io"
fn main() -> int {
    var big = slice(int, 40000000)
    io.println(big.len)
    return 0
}
LING
cat > "$BUILD_DIR/cli/assert.ling" <<'LING'
import "io"
fn main() -> int {
    var n = 3
    assert(n == 4)
    io.println("不该到这")
    return 0
}
LING
for t in oob oom assert; do
    "$LINGC" -t android --heap=262144 -o "$BUILD_DIR/cli/$t" "$BUILD_DIR/cli/$t.ling" >/dev/null
done
chk oob "下标越界" "$BUILD_DIR/cli/oob.ling"
chk oom "语言堆不够" "$BUILD_DIR/cli/oom.ling"
chk assert "断言失败" "$BUILD_DIR/cli/assert.ling"
echo "CLI: fail=$fail"
[ $fail -eq 0 ] && echo "CLI=PASS" || echo "CLI=FAIL"