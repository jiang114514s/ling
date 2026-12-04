#!/bin/sh
# diag.sh — 检查「出错时说的是人话、还指得出哪一行」。
#
# 覆盖四件事：
#   1) 运行期陷阱带源码位置：除零 106、越界 102、空指针 103
#   2) 编译期报错回显源码行，并用 ^ 指向出错的名字
#   3) 没有 main 时，报错指向用户文件而不是最后加载的库文件
#   4) 关掉检查的开关确实能关（--no-div-check / --no-nil-check）
#
# 这些都是「故意要失败」的用例，所以比对的是输出文本和退出码，不是「rc=0」。
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
[ -f "$R/build/lingc" ] || sh "$R/scripts/build.sh"
. "$R/scripts/lingc_path.sh"
D="$BUILD_DIR/diag"; mkdir -p "$D"
fail=0

mk() {  # mk 名字 <<'LING' ... LING
    name=$1; cat > "$D/$name.ling"
}

# ---- 用例 ----
mk divz <<'LING'
import "io"
fn main() -> int {
    var a = 7
    var b = 0
    io.println(a / b)
    return 0
}
LING

mk oob <<'LING'
import "io"
fn main() -> int {
    var s = slice(int, 4)
    io.println(s[9])
    return 0
}
LING

mk nil <<'LING'
import "io"
fn main() -> int {
    var p: *int
    io.println(*p)
    return 0
}
LING

mk nomain <<'LING'
import "io"
fn helper() -> int {
    io.println("hi")
    return 0
}
LING

mk undef <<'LING'
import "io"
fn main() -> int {
    var ok = 1
    io.println(tpyo)
    return 0
}
LING

chk_run() {   # chk_run 名字 期望片段 期望退出码
    name=$1; want=$2; wantrc=$3
    out=$("$D/$name" 2>&1); rc=$?
    if echo "$out" | grep -q "$want" && [ "$rc" = "$wantrc" ]; then
        echo "PASS $name 报位置（rc=$rc）：$(echo "$out" | head -1)"
    else
        echo "FAIL $name 期望「$want」且 rc=$wantrc，实际 rc=$rc：$(echo "$out" | head -2 | tr '\n' ' ')"
        fail=$((fail+1))
    fi
}

chk_compile() {  # chk_compile 名字 期望片段
    name=$1; want=$2
    if "$LINGC" -t linux -o "$D/$name.out" "$D/$name.ling" > "$D/$name.log" 2>&1; then
        echo "FAIL $name 本该编译失败却成功了"; fail=$((fail+1)); return
    fi
    if grep -q "$want" "$D/$name.log"; then
        echo "PASS $name 报错可读：$(grep -m1 "$want" "$D/$name.log")"
    else
        echo "FAIL $name 期望看到「$want」，实际：$(head -2 "$D/$name.log" | tr '\n' ' ')"
        fail=$((fail+1))
    fi
}

# 编译这三支（除零/越界/空指针要真跑起来才看得到）
for t in divz oob nil; do
    "$LINGC" -t linux -o "$D/$t" "$D/$t.ling" > "$D/$t.build.log" 2>&1 || {
        echo "FAIL $t 编译不过：$(head -2 "$D/$t.build.log" | tr '\n' ' ')"; fail=$((fail+1)); }
done

chk_run divz "除数为 0" 106
chk_run oob  "下标越界" 102
chk_run nil  "空指针解引用" 103

# 位置信息必须是「文件:行」形状
for t in divz oob nil; do
    if "$D/$t" 2>&1 | head -1 | grep -qE '\.ling:[0-9]+'; then
        echo "PASS $t 输出里带 文件:行"
    else
        echo "FAIL $t 输出里没有 文件:行：$("$D/$t" 2>&1 | head -1)"; fail=$((fail+1))
    fi
done

chk_compile nomain "找不到入口函数 main()"
# 入口报错必须指回用户文件，不能顶着库文件名
if grep -q 'rt/.*\.ling' "$D/nomain.log"; then
    echo "FAIL nomain 报错指向了库文件：$(head -1 "$D/nomain.log")"; fail=$((fail+1))
else
    echo "PASS nomain 报错指向用户文件"
fi

chk_compile undef "未定义 'tpyo'"
if grep -qE '^ *4 \|' "$D/undef.log" && grep -q '\^' "$D/undef.log"; then
    echo "PASS undef 回显了源码行并标出位置"
else
    echo "FAIL undef 没有回显源码行/^：$(cat "$D/undef.log" | tail -3 | tr '\n' ' ')"; fail=$((fail+1))
fi

# 开关能关掉检查
"$LINGC" -t linux --no-div-check -o "$D/divz_off" "$D/divz.ling" >/dev/null 2>&1 &&
    { "$D/divz_off" >/dev/null 2>&1; [ $? -eq 0 ] \
        && echo "PASS --no-div-check 关掉了除零检查" \
        || { echo "FAIL --no-div-check 没生效"; fail=$((fail+1)); }; }

"$LINGC" -t linux --no-nil-check -o "$D/nil_off" "$D/nil.ling" >/dev/null 2>&1 &&
    { "$D/nil_off" >/dev/null 2>&1; rc=$?; [ $rc -ne 103 ] \
        && echo "PASS --no-nil-check 关掉了空指针检查（rc=$rc）" \
        || { echo "FAIL --no-nil-check 没生效"; fail=$((fail+1)); }; }

echo "DIAG: fail=$fail"
[ $fail -eq 0 ] && echo "DIAG=PASS" || echo "DIAG=FAIL"
exit $fail