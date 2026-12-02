#!/usr/bin/env python3
# 从 rt/common/*.ling 自动生成库 API 手册
import os, re, sys

# 路径相对本脚本定位：脚本在 <根>/ling/tools/，手册在 <根>/库API手册.md
HERE = os.path.dirname(os.path.abspath(__file__))
LING = os.path.dirname(HERE)                 # <根>/ling
ROOT = os.path.dirname(LING)                 # <根>
RT = os.environ.get("LING_RT", os.path.join(LING, "rt", "common"))
OUT = os.environ.get("LING_API_OUT", os.path.join(ROOT, "库API手册.md"))

# 模块标题与一句话说明
DESC = {
    "str":   "字符串（不可变，带长度）",
    "list":  "动态数组",
    "map":   "哈希表",
    "bytes": "可变字节缓冲",
    "fmt":   "格式化",
    "math":  "数学",
    "utf8":  "UTF-8 文本处理（中文）",
    "sort":  "排序",
    "json":  "JSON 解析与生成",
    "path":  "路径处理",
    "fs":    "文件系统",
    "time":  "时间",
    "rand":  "随机数",
    "env":   "环境变量",
    "args":  "命令行参数",
    "os":    "操作系统信息",
    "test":  "测试辅助",
    "mem":   "内存池",
    "io":    "输入输出",
    "dyn":   "动态容器（Vec/Text）",
    "event": "动态事件队列（周期/取消）",
    "gui":   "宿主界面协议",
    "ui":    "声明式界面层（主题/布局原语/属性）",
    "input_event": "输入事件源",
    "glob":   "通配符匹配（* ? [abc] [a-z] [!abc]）",
    "errno":  "错误码到文本（Linux errno 表 + 常用常量）",
    "tty":    "终端控制（光标/清屏/样式/256 色/真彩/标题/响铃）",
    "手机":   "手机能力（吐司/通知/震动/复制，输出 @@LING 指令由宿主执行）",
}

def sig_of(line):
    """把一行 fn 定义整理成签名 + 注释"""
    line = line.strip()
    # 去掉行尾 {
    line = re.sub(r'\s*\{\s*$', '', line)
    # 单行函数体： fn f(a: int) -> int { return a }  → 只保留签名
    m = re.match(r'^(?:pub\s+)?fn\s+([\w\u4e00-\u9fff]+)\s*\(([^)]*)\)\s*(->\s*[^{]+)?', line)
    if not m:
        return None
    name, pars, ret = m.group(1), m.group(2), (m.group(3) or "").strip()
    pars = re.sub(r'\s+', ' ', pars).strip()
    ret = re.sub(r'\s+', ' ', ret)
    return name, pars, ret

def main():
    mods = sorted(f[:-5] for f in os.listdir(RT) if f.endswith(".ling"))
    lines = []
    lines.append("# 翎 · 标准库 API 手册")
    lines.append("")
    lines.append("> 本手册由 `rt/common/*.ling` 源码自动提取，随编译器版本同步。")
    lines.append("> 用法：`> 模块名` 引入后调用 `模块名.函数(参数)`。")
    lines.append("")
    lines.append(f"共 **{len(mods)}** 个模块。")
    lines.append("")
    lines.append("## 索引")
    lines.append("")
    for m in mods:
        d = DESC.get(m, "")
        lines.append(f"- [`{m}`](#{m}) — {d}")
    lines.append("")

    total = 0
    for m in mods:
        path = os.path.join(RT, m + ".ling")
        src = open(path, encoding="utf-8").read()
        lines.append("---")
        lines.append("")
        lines.append(f"## {m}")
        lines.append("")
        d = DESC.get(m, "")
        if d:
            lines.append(f"*{d}*")
            lines.append("")
        # 模块头注释（文件开头的 # 注释块）作为简介
        head = []
        for ln in src.split("\n")[:8]:
            if ln.startswith("#"):
                t = ln.lstrip("#").strip()
                if t and not t.startswith("翎 运行时"):
                    head.append(t)
            elif ln.strip() and not ln.startswith("#"):
                break
        if head:
            lines.append("> " + " ".join(head))
            lines.append("")

        fns = []
        cur_comment = []
        for ln in src.split("\n"):
            st = ln.strip()
            if st.startswith("#"):
                c = st.lstrip("#").strip()
                if c:
                    cur_comment.append(c)
                continue
            if re.match(r'^(pub\s+)?fn\s', st) and st.startswith("fn "):
                r = sig_of(st)
                if r:
                    fns.append((r, " ".join(cur_comment)))
            if st and not st.startswith("#"):
                cur_comment = []

        if not fns:
            lines.append("（本模块无可调用函数，里面是类型定义）")
            lines.append("")
            continue

        total += len(fns)
        lines.append("```ling")
        for (name, pars, ret), cm in fns:
            args = f"({pars})" if pars else "()"
            rt = f" -> {ret.replace('->','').strip()}" if ret else ""
            lines.append(f"{m}.{name}{args}{rt}")
            if cm:
                lines.append(f"    # {cm}")
        lines.append("```")
        lines.append("")

    lines.append("---")
    lines.append("")
    lines.append(f"合计 **{total}** 个函数。")
    lines.append("")
    lines.append("## 常见坑")
    lines.append("")
    lines.append("- **字符串长度**是属性不是函数：写 `s.len`，不是 `s.len()`。")
    lines.append("- **遍历数组**必须写上界整数：`* i in 0..len(容器)`，循环体里取 `容器[i]`。")
    lines.append("- **切片遍历**可以直接用变量名：`* x in 切片` 也行，但数组不行。")
    lines.append("- **`> 模块` 要写在文件最上方**，且在 `= main()` 之前。")
    lines.append("- 编译产物里的绝对地址是写死的；用 IDE 的「运行」按钮时基址会自动处理。")
    lines.append("")
    open(OUT, "w", encoding="utf-8").write("\n".join(lines))
    print(f"写出 {OUT}")
    print(f"模块 {len(mods)} 个，函数 {total} 个")
    print(f"行数 {len(lines)}")

main()