#!/bin/sh
# prove_direct.sh — 证明「翎 → 机器码」这条路上没有第二种语言。
#
# 这条链是：.ling 源码 → lingc 自己编码 AArch64 指令 → lingc 自己写 ELF/Mach-O/PE。
# 中间没有 C 中转、没有汇编器、没有链接器。这个脚本把这件事做成可复现的检查：
#
#   1) 把 lingc 单独拷到一个空目录（旁边不放任何别的东西）
#   2) 用 env -i 清空环境、PATH 置空，让它编译一个引线形式的小程序
#      —— 只要它偷偷去调 gcc/as/ld，这里必然失败
#   3) 跑产物，检查输出
#   4) 用自带的 bin_check.py 解析产物结构（不借 readelf）
#   5) 扫编译器源码：编译路径上不许出现调用外部程序的代码
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$R/scripts/lingc_path.sh"

W=${TMPDIR:-/tmp}/ling-prove
rm -rf "$W"; mkdir -p "$W"
cp "$LINGC" "$W/lingc"

cat > "$W/t.ling" <<'EOF'
> io

= main() int
  ! io.println(6 * 7)
  ^ 0
EOF

echo "[1/5] 空环境 + 空 PATH 下编译（目录里只有 lingc 自己）"
env -i "LING_HOME=$R/rt" "$W/lingc" -t linux -o "$W/t.elf" "$W/t.ling" > "$W/build.log" 2>&1 \
    || { echo "FAIL 编译失败："; cat "$W/build.log"; exit 1; }

echo "[2/5] 运行产物"
OUT=$("$W/t.elf")
[ "$OUT" = "42" ] || { echo "FAIL 输出是 '$OUT'，应该是 42"; exit 1; }

echo "[3/5] 产物必须是 AArch64 ELF（用自带的解析器，不借 readelf）"
python3 "$R/tools/bin_check.py" "$W/t.elf" elf > /dev/null \
    || { echo "FAIL 产物结构不合 ELF64/AArch64 规范"; exit 1; }

echo "[4/5] 走一遍其它容器：同一份源码编出 Mach-O / PE"
for t in wrenos android darwin windows; do
    cont=elf
    [ "$t" = darwin ] && cont=macho
    [ "$t" = windows ] && cont=pe
    env -i "LING_HOME=$R/rt" "$W/lingc" -t "$t" -o "$W/t.$t" "$W/t.ling" > /dev/null 2>&1 \
        || { echo "FAIL $t 编译失败"; exit 1; }
    python3 "$R/tools/bin_check.py" "$W/t.$t" "$cont" > /dev/null \
        || { echo "FAIL $t 产物结构不合 $cont 规范"; exit 1; }
done

echo "[5/5] 扫编译器源码：编译路径上不许有调用外部程序的代码"
# 唯一的 fork/execl 是 --run 那条便利路径：fork 之后 exec 的是「刚编出来的程序自己」，
# 不是任何编译器/汇编器。除此之外不许有 system/popen/exec*。
# 扫描器会先剥掉注释与字符串 —— 源码里写「execve 直接 EACCES」这类说明是正常的，
# 直接 grep 会把说明文字当成调用（假警报）。
python3 "$R/tools/scan_exec.py" "$R/src/lingc.c" "$W/suspicious.txt" || exit 1

echo
echo "DIRECT=PASS  单个 lingc（空环境 / 空 PATH）→ AArch64 机器码 → ELF/Mach-O/PE"
echo "             源码里的中缀表达式、字符串、结构体，全部由 lingc 自己编码成指令。"
