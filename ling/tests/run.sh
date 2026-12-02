#!/bin/sh
# run.sh — 翎的一键回归
#   1) 所有示例/测试在 6 个目标上编译 + 容器结构校验
#   2) 本机（Android 上的 Linux 内核）能真跑的：跑起来并逐字比对期望输出
#   3) WrenOS 侧的逐字比对由 scripts/cross_check.sh（QEMU）负责
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
export LING_HOME=${LING_HOME:-$R/rt}
[ -f "$R/build/lingc" ] || sh "$R/scripts/build.sh"
. "$R/scripts/lingc_path.sh"
OUTD="$BUILD_DIR/tests"; mkdir -p "$OUTD"
fail=0
skip=0
TARGETS="wrenos linux android freebsd darwin windows"

python3 "$R/tools/api_check.py" || { echo "FAIL sys 后端接口契约"; fail=$((fail+1)); }
# 诊断质量：错误要指得出「文件:行」，运行期陷阱要带位置
if ! sh "$R/tests/diag.sh" > "$OUTD/diag.log" 2>&1; then
    echo "FAIL 诊断路径："; grep '^FAIL' "$OUTD/diag.log" | head -6; fail=$((fail+1))
fi
# 文档里的翎代码块必须编得过（docs 说谎就红）
if ! python3 "$R/tools/doc_check.py" > "$OUTD/doc.log" 2>&1; then
    echo "FAIL 文档代码块编不过："; grep '^FAIL' "$OUTD/doc.log" | head -6; fail=$((fail+1))
fi
for f in "$R"/tests/*.ling "$R"/examples/*.ling; do
    [ -f "$f" ] || continue
    base=$(basename "$f" .ling)
    case "$base" in run|spawn|multitask) continue;; esac
    for t in $TARGETS; do
        cont=elf
        [ "$t" = darwin ] && cont=macho
        [ "$t" = windows ] && cont=pe
        if ! "$LINGC" -t $t -o "$OUTD/$base.$t" "$f" > "$OUTD/$base.$t.log" 2>&1; then
            echo "FAIL 编译 $base -> $t"; sed 's/^/      /' "$OUTD/$base.$t.log"; fail=$((fail+1)); continue
        fi
        if ! python3 "$R/tools/bin_check.py" "$OUTD/$base.$t" $cont > /dev/null 2>&1; then
            echo "FAIL 容器 $base -> $t"; python3 "$R/tools/bin_check.py" "$OUTD/$base.$t" $cont || true
            fail=$((fail+1))
        fi
        skip=$((skip+1))
    done
    # WrenOS 的 64 页装载上限是硬约束，超了要立刻知道
    pg=$(sed -n 's/.*映射=\([0-9]*\) 页.*/\1/p' "$OUTD/$base.wrenos.log" | head -1)
    if [ "${pg:-0}" -gt 64 ]; then
        echo "FAIL 页数 $base = $pg 页 > WrenOS 上限 64"; fail=$((fail+1))
    fi
done
echo "  编译+容器校验：$skip 个产物"

# 通用逐字比对：<目录>/<名字>.ling 旁边放 <目录>/<名字>.expect.txt 就会被跑起来比对
for ef in "$R"/tests/*.expect.txt "$R"/examples/*.expect.txt; do
    [ -f "$ef" ] || continue
    base=$(basename "$ef" .expect.txt)
    dir=$(dirname "$ef")
    src="$dir/$base.ling"
    [ -f "$src" ] || continue
    "$LINGC" -t linux -o "$OUTD/$base" "$src" >/dev/null
    # 关键：必须喂 /dev/null。测试程序里可能有读 stdin 的（io.read_line/ask），
    # 不给输入就会永久阻塞 —— 在 PRoot 下连 kill 都杀不掉，整个沙盒会僵死。
    # 需要真输入：在旁边放 <名字>.stdin.txt（没有就喂 /dev/null）。
    if [ -f "$dir/$base.stdin.txt" ]; then
        "$OUTD/$base" > "$OUTD/$base.actual.txt" 2>&1 < "$dir/$base.stdin.txt"
    else
        "$OUTD/$base" > "$OUTD/$base.actual.txt" 2>&1 < /dev/null
    fi
    if [ $? -eq 0 ]; then
        if diff -u "$ef" "$OUTD/$base.actual.txt" > "$OUTD/$base.diff" 2>&1; then
            echo "PASS $base 本机输出逐字一致（$(wc -l < "$ef") 行）"
        else
            echo "FAIL $base 本机输出不符：见 $OUTD/$base.diff"; fail=$((fail+1))
        fi
    else
        echo "FAIL $base 本机运行崩溃（rc=$?）"; fail=$((fail+1))
    fi
done

echo "TESTS: fail=$fail"
[ $fail -eq 0 ] && echo "TESTS=PASS" || echo "TESTS=FAIL"
exit $fail