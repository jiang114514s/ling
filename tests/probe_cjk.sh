#!/bin/sh
# probe_cjk.sh — 中文形式的边界探针：每条都要求「编过并给出预期输出」或「人话报错」
cd "$(dirname "$0")/.." || exit 1
export LING_HOME=${LING_HOME:-$PWD/rt}
LINGC=${LINGC:-$PWD/build/lingc}
T=$(mktemp -d)
RES="$T.results"; : > "$RES"

# 用例：名字 | 期望输出（空=期望编译失败）
run() {
    name=$1; expect=$2
    src="$T/$name.ling"
    cat > "$src"
    if "$LINGC" -t linux -o "$src.o" "$src" > "$src.log" 2>&1; then
        if [ -z "$expect" ]; then
            echo "FAIL $name: 竟然编过了（预期拒绝）"; echo F >> "$RES"; return
        fi
        got=$("$src.o" 2>&1)
        if [ "$got" = "$expect" ]; then echo P >> "$RES"; echo "OK   $name"
        else echo "FAIL $name: 输出不符"; echo "  期望: $expect"; echo "  实际: $got"; echo F >> "$RES"; fi
    else
        if [ -n "$expect" ]; then
            echo "FAIL $name: 编译失败"; sed 's/^/     /' "$src.log"; echo F >> "$RES"
        else
            msg=$(head -1 "$src.log")
            case "$msg" in
                *error*) echo P >> "$RES"; echo "OK   $name  →  $msg" ;;
                *) echo "FAIL $name: 报错不像人话：$msg"; echo F >> "$RES" ;;
            esac
        fi
    fi
}

# 1. ※ 注释在文件末尾、没有换行
printf '引入 "io"\n函数 main() -> 整数 { io.println(1) 返回 0 } ※ 末尾注释无换行' | run t1_eof_comment "1"

# 2. 「」 里的转义
printf '引入 "io"\n函数 main() -> 整数 { io.println(「a\\tb」) 返回 0 }\n' | run t2_escape "a	b"

# 3. 空字符串两种写法
printf '引入 "io"\n函数 main() -> 整数 { 可变 a = ""  可变 b = 「」  io.println(a.len) io.println(b.len) 返回 0 }\n' | run t3_empty_str "0
0"

# 4. 「」 里出现 ASCII 引号与的
printf '引入 "io"\n函数 main() -> 整数 { io.println(「他说 \"的\"」) 返回 0 }\n' | run t4_quotes_inside '他说 "的"'

# 5. 字符串里的中文标点不该被切
printf '引入 "io"\n函数 main() -> 整数 { io.println("a。b；c，d：e（f）") 返回 0 }\n' | run t5_punct_in_str "a。b；c，d：e（f）"

# 6. 注释里的中文标点
printf '引入 "io"\n※ 注释里写。；，：（）【】→ 不该有事\n函数 main() -> 整数 { io.println(2) 返回 0 }\n' | run t6_punct_in_comment "2"

# 7. 「」 未闭合 → 必须报错
printf '引入 "io"\n函数 main() -> 整数 { io.println(「没闭合) 返回 0 }\n' | run t7_unterminated ""

# 8. 「」 跨行 → 必须报错（不给裸换行）
printf '引入 "io"\n函数 main() -> 整数 { io.println(「跨\n行」) 返回 0 }\n' | run t8_multiline ""

# 9. 的 在表达式开头 → 报错而不是崩
printf '引入 "io"\n函数 main() -> 整数 { 的 x 返回 0 }\n' | run t9_dot_first ""

# 10. 全角标点混排的完整程序
printf '引入 "io"\n函数 加一（a：整数）→ 整数 { 返回 a + 1 }\n函数 main（）→ 整数 {\n    设 x = 加一（41）。\n    io.println（x）\n    返回 0\n}\n' | run t10_fullwidth "42"

# 11. 全角【】当数组下标
printf '引入 "io"\n函数 main() -> 整数 { 可变 s = slice(整数, 3)  s【0】 = 5  io.println(s【0】) 返回 0 }\n' | run t11_brackets "5"

# 12. 与/或/非
printf '引入 "io"\n函数 main() -> 整数 { 如果 真 与 非 假 { io.println(3) } 返回 0 }\n' | run t12_logic "3"

# 13. 缓行 与 打断/继续
printf '引入 "io"\n函数 main() -> 整数 {\n    可变 i = 0\n    当 真 { i += 1  如果 i > 2 { 打断 } }\n    io.println(i)\n    返回 0\n}\n' | run t13_break "3"

# 14. 的 成员访问链
printf '引入 "io"\n类型 A = 结构 { n：整数 }\n类型 B = 结构 { a：A }\n函数 main() -> 整数 {\n    可变 b：B\n    b 的 a 的 n = 9\n    io.println(b 的 a 的 n)\n    返回 0\n}\n' | run t14_chain "9"

# 15. → 与 -> 混用
printf '引入 "io"\n函数 f() → 整数 { 返回 1 }\n函数 g() -> 整数 { 返回 f() + 1 }\n函数 main() -> 整数 { io.println(g()) 返回 0 }\n' | run t15_arrow "2"

# 16. 空 与 假/真
printf '引入 "io"\n函数 main() -> 整数 {\n    可变 p：*整数 = 空\n    如果 p == 空 { io.println(4) }\n    返回 0\n}\n' | run t16_null "4"

# 17. 结构体字段名用中文关键字同形词（复合词）
printf '引入 "io"\n类型 记录 = 结构 { 真值：整数 }\n函数 main() -> 整数 {\n    可变 r：记录\n    r 的 真值 = 6\n    io.println(r 的 真值)\n    返回 0\n}\n' | run t17_field_kw "6"

# 18. 半个「 结尾（截断）→ 人话报错
printf '引入 "io"\n函数 main() -> 整数 { io.println(1) 返回 0 }\n\xe3\x80' | run t18_truncated ""

# 19. 半个 ※ 结尾（截断）
printf '引入 "io"\n函数 main() -> 整数 { io.println(5) 返回 0 }\n\xe2\x80' | run t19_truncated_note ""

# 20. UTF-8 BOM（Windows 记事本默认写）+ ASCII 形式
printf '\xef\xbb\xbfimport "io"\nfn main() -> int { io.println(6) return 0 }\n' | run t20_bom_ascii "6"

# 21. UTF-8 BOM + 中文形式
printf '\xef\xbb\xbf※ BOM\n引入 "io"\n函数 main（）→ 整数 { io.println（「BOM+中文」） 返回 0 }\n' | run t21_bom_cjk "BOM+中文"

# 22. 全角括号当 if 的括号
printf '引入 "io"\n函数 main() -> 整数 { 如果（真）{ io.println(7) } 返回 0 }\n' | run t22_fullwidth_paren "7"

# 23. 字符串里含 ※ / 的 / → / 半个「（首尾「」配对）
printf '引入 "io"\n函数 main() -> 整数 { io.println(「有 ※ 和 的 和 → 和「」) 返回 0 }\n' | run t23_specials_in_str "有 ※ 和 的 和 → 和「"

# 24. 注释里有不闭合的「与→，不该影响下一行
printf '引入 "io"\n※ 注释里放不闭合的「 和 → 和 。；，\n函数 main() -> 整数 { io.println(8) 返回 0 }\n' | run t24_open_quote_in_comment "8"

# 25. 全角句号当语句分隔
printf '引入 "io"\n函数 main() -> 整数 { 设 x = 1。设 y = 2。io.println（x + y） 返回 0 }\n' | run t25_fullwidth_semi "3"

# 26. 「」 嵌套：外层到第一个 」 结束（确定性）
printf '引入 "io"\n函数 main() -> 整数 { io.println(「a「b」) 返回 0 }\n' | run t26_nested "a「b"

pass=$(grep -c P "$RES" 2>/dev/null); pass=${pass:-0}
fail=$(grep -c F "$RES" 2>/dev/null); fail=${fail:-0}
echo
echo "PROBE-CJK: 通过 $pass，失败 $fail"
[ "$fail" -eq 0 ] && echo "PROBE-CJK=PASS" || echo "PROBE-CJK=FAIL"
rm -rf "$T" "$RES"
[ "$fail" -eq 0 ]
