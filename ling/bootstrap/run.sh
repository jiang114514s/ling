#!/bin/sh
# run.sh — 自举编译器的回归
#
# 链路：lingc（宿主编译器）先把 bootstrap/lingc.ling 编成 boot3，
# 再用 boot3 去编一批 .ling 用例，**和宿主编译器逐个对比退出码**。
#
# 为什么用「对比」而不是「写死期望值」：对比能同时抓住两边的错，
# 而且随机程序也能自动验（见 tools/fuzz_bootstrap.py）。
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
W=${TMPDIR:-/tmp}/ling-bootstrap
rm -rf "$W"; mkdir -p "$W"
. "$R/scripts/lingc_path.sh"

echo "[1/3] 宿主 lingc 编译自举编译器"
"$LINGC" -t linux -o "$W/boot3" "$R/bootstrap/lingc.ling" > "$W/boot3.log" 2>&1 || {
    echo "FAIL 自举编译器本身编不过："; cat "$W/boot3.log"; exit 1; }
chmod +x "$W/boot3"

echo "[2/3] 固定用例：自举 vs 宿主，退出码必须一致"
fail=0
n=0
check() {                       # check <名字> <源码文件>
    name=$1; src=$2
    n=$((n+1))
    rm -f "$W/$name.boot" "$W/$name.host"
    if ! "$W/boot3" "$src" "$W/$name.boot" > "$W/$name.blog" 2>&1; then
        echo "FAIL $name 自举编译器编不过："; sed 's/^/      /' "$W/$name.blog"; fail=$((fail+1)); return
    fi
    "$LINGC" -t linux -o "$W/$name.host" "$src" > /dev/null 2>&1
    chmod +x "$W/$name.boot" "$W/$name.host"
    # 产物可能故意崩（往只读地址写的用例）：取退出码，不要让 set -e 掀桌子。
    b=0; "$W/$name.boot" || b=$?
    h=0; "$W/$name.host" || h=$?
    if [ "$b" != "$h" ]; then
        echo "FAIL $name 自举=$b 宿主=$h"; fail=$((fail+1)); return
    fi
    echo "PASS $name → $b"
}

mkdir -p "$W/cases"
c() { printf '%s' "$2" > "$W/cases/$1.ling"; check "$1" "$W/cases/$1.ling"; }

c lit42   '= main() int
  ^ 6 * 7
'
c paren   '= main() int
  ^ (2 + 3) * (10 - 4) / 2 - 1
'
c unary   '= main() int
  ^ -5 + 100 / 4
'
c mod     '= main() int
  ^ 47 % 5
'
c vars    '= main() int
  @ a int = 10
  @ b int = 32
  $ a = a + b
  ^ a
'
c ifelse  '= main() int
  @ x int = 7
  ? x > 5
    ^ 100
  \
    ^ 200
'
c elif    '= main() int
  @ x int = 3
  ? x > 5
    ^ 1
  \ x > 2
    ^ 2
  \
    ^ 3
'
c loop    '= main() int
  @ i int = 0
  @ s int = 0
  ~ i < 10
    $ s = s + i
    $ i = i + 1
  ^ s
'
c break   '= main() int
  @ i int = 0
  ~ i < 100
    $ i = i + 1
    ? i == 5
      ~ (跳出)
  ^ i
'
c continue '= main() int
  @ i int = 0
  @ s int = 0
  ~ i < 8
    $ i = i + 1
    ? i % 2 == 0
      ~ (继续)
    $ s = s + i
  ^ s
'
c call    '= add(a int, b int) int
  ^ a + b

= main() int
  ^ add(20, 22)
'
c fib     '= fib(n int) int
  ? n < 2
    ^ n
  ^ fib(n - 1) + fib(n - 2)

= main() int
  ^ fib(10)
'
c nested  '= main() int
  @ i int = 0
  @ s int = 0
  ~ i < 5
    @ j int = 0
    ~ j < 5
      $ j = j + 1
      ? j == 3
        ~ (跳出)
      $ s = s + 1
    $ i = i + 1
  ^ s
'

c strings '= sink(x str) int
  ^ 0

= main() int
  ! sink("abc")
  ! sink("翎语言")
  ^ 0
'

# '> 引入' 行以前没被测过：顶层那个「先判断再执行」的循环遇到行首记号
# 条件恒真，一次都不跑也永远退不出（挂死）。每加一条路径就配一条用例。
c imports '> io
> mem
> str

= main() int
  ^ 42
'

c import_mid '> io

= helper() int
  ^ 9

= main() int
  ^ helper()
'

# 布尔运算符 and / or / not。
#
# 这条路径以前**完全没被测过**：编译器自己源码里用了 33 处 and/or，
# 而 16 条用例里一条都没有，于是 `? a and b` 一直报「看不懂的语句」，
# 编译自身时必然卡住。加进来就是为了钉死它。
#
# 翎的 and/or 是**强类型**的：两侧必须是 bool（比较式或 not 表达式），
# 写 `1 and 1` 宿主会拒绝。所以用例里一律用比较式。
c bool_and '= main() int
  @ a int = 3
  @ b int = 4
  ? a > 2 and b > 3
    ^ 100
  ^ 200
'
c bool_and_f '= main() int
  @ a int = 3
  @ b int = 4
  ? a > 2 and b > 99
    ^ 100
  ^ 200
'
c bool_or '= main() int
  @ a int = 3
  @ b int = 4
  ? a > 99 or b > 3
    ^ 100
  ^ 200
'
# 优先级：or 比 and 松。a and b or c == (a and b) or c
c bool_prec '= main() int
  @ a bool = true
  @ b bool = true
  @ c bool = false
  @ r int = 0
  ? a and b or c
    $ r = r + 1
  ? (a or b) and c
    $ r = r + 2
  ? (a and c) or b
    $ r = r + 4
  ^ r
'
# 括号里的布尔：(a and b) 必须走布尔解析，不能被当成算术括号
c bool_paren '= main() int
  @ a bool = true
  @ b bool = false
  @ r int = 0
  ? (a and b) or a
    $ r = r + 1
  ? not (a and b)
    $ r = r + 2
  ? (a or b) and not b
    $ r = r + 4
  ^ r
'
# 短路：左边假 → 右边**不求值**。side 有副作用，能看出到底算没算。
# （注意参数按值传递，所以看的是 side 自己的返回值，不是外面的 n。）
c bool_shortcircuit '= side(x int) bool
  ^ x > 0

= main() int
  @ a int = 0
  @ b int = 5
  @ r int = 0
  ? a > 0 and side(b)
    $ r = r + 1
  ? a > 0 or side(b)
    $ r = r + 2
  ? b > 0 and side(b)
    $ r = r + 4
  ^ r
'
# not：接任意值；接布尔式；嵌套
c bool_not '= main() int
  @ r int = 0
  ? not 0
    $ r = r + 1
  ? not 1
    $ r = r + 2
  ? not (1 == 2)
    $ r = r + 4
  ? not (1 == 1)
    $ r = r + 8
  ^ r
'
# true / false / null 字面量
c bool_literals '= main() int
  @ a bool = true
  @ b bool = false
  ? a
    ^ 7
  ^ 9
'

# 比较与布尔混用 —— 编译器自己源码里全是这种（`^ c >= 48 and c <= 57`）。
# 单独测比较、单独测布尔都不够，得测两者揉在一起。
c bool_mixed '= main() int
  @ a int = 1
  @ b int = 2
  @ r int = 0
  ? a == b and b > 1
    $ r = r + 1
  ? a != b or a > 99
    $ r = r + 2
  ? not (a == b) and b == 2
    $ r = r + 4
  ^ r
'

#
# 怎么验：这里比不了运行结果 —— 真正跑起来需要一块可写内存，而
# mem.alloc 的机器码目前不在自举产物里（`> 引入` 还没真链接），
# 碰了就 panic；写死一个地址又会段错误，两边都崩，等于没验。
# 也没法逐条比指令 —— 宿主把整个运行时编进去（2000+ 条），自举只有 33 条，
# 布局根本不同。
#
# 结构体用例分两条：
# 1) 字段访问只出现在**不执行的分支**里 —— 解引用不会发生，代码必须生成对；
# 2) 错误路径 —— 不存在的字段必须如实报错，不能编出垃圾。
#
# 为什么不比较运行结果：真正解引用需要一块可写内存，而 mem.alloc 的机器码
# 目前不在自举产物里（`> 引入` 还没真链接），碰了就 panic；写死一个地址
# 又会段错误，两边都崩，等于没验。
# 等第四步做完（模块链接 + 真实分配），再把运行结果和指令比对都加回来。
# 第 2 条不走 c/check（check 期望编过），单独在下面校验。
printf '%s' ': P
  a int

= main() int
  @ p *P = null
  ^ p.nosuch
' > "$W/cases/struct_bad_field.ling"
# 字段访问只出现在**不执行的分支**里：解引用不会发生，但代码必须生成对。
# 两个编译器都应返回 33 —— 走错分支（比如条件反了）会段错误或返回别的值。
c struct_dead_branch ': P
  a int
  b int

= main() int
  @ p *P = null
  ? 1 == 2
    $ p.a = 5
    $ p.b = 7
    ^ p.a + p.b
  ^ 33
'
n=$((n+1))
if "$W/boot3" "$W/cases/struct_bad_field.ling" "$W/sbf.boot" > "$W/sbf.log" 2>&1 \
   && "$LINGC" -t linux -o "$W/sbf.host" "$W/cases/struct_bad_field.ling" > /dev/null 2>&1; then
    echo "FAIL 不存在的字段竟然编过了（两边都该拒绝）"; fail=$((fail+1))
elif grep -q '没有字段' "$W/sbf.log"; then
    echo "PASS struct_bad_field → 如实报「没有字段」"
else
    echo "FAIL struct_bad_field 报的不是「没有字段」："; sed 's/^/      /' "$W/sbf.log"
    fail=$((fail+1))
fi

# 下面三条是 Windows 侧的差分回归（tools/bootstrap_diff.py）先跑出来的：
# 原来 26 条里没有对应项，补齐。
#
# 比较当返回值，且函数返回 int（不是 bool）——README 第 16 条那个 bug
# （`^ x > 0` 里的 `> 0` 被当成下一条语句）就藏在 bool 返回类型之外。
c cmpret '= side(x int) int
  ^ x > 0

= main() int
  @ r int = 0
  ? side(3) == 1
    $ r = r + 10
  ? side(-3) == 0
    $ r = r + 20
  ^ r
'
# 顶层全局变量（常量初值）：自举编译器第四步剩下的缺口之一，
# README 的缺口表里写着「卡在这」，但一条回归都没钉过。
c globals '@ GA int = 7
@ GB int = 5

= helper(n int) int
  ^ n * GA + GB

= main() int
  ^ helper(3) % 200
'
# 多参数：call 只测了 2 个参数；3 个、4 个（上限）以及实参求值顺序没测过。
c args4 '= mix3(a int, b int, c int) int
  ^ a * 100 + b * 10 + c

= mix4(a int, b int, c int, d int) int
  ^ a - b + c * d

= main() int
  ^ mix3(1, 2, 3) % 200 + mix4(9, 4, 3, 2)
'

echo "[3/3] 产物必须是合法 AArch64 ELF"
if python3 "$R/tools/bin_check.py" "$W/lit42.boot" elf > /dev/null 2>&1; then
    echo "PASS 容器结构（ELF64/AArch64）"
else
    echo "FAIL 容器结构不合规范"; fail=$((fail+1))
fi

echo "BOOTSTRAP: 用例 $n，失败 $fail"
[ "$fail" = 0 ] && echo "BOOTSTRAP=PASS" || echo "BOOTSTRAP=FAIL"
exit $fail
