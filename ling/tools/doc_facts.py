#!/usr/bin/env python3
"""doc_facts.py — 文档里的「数字」必须从源码里量出来，不能手写。

背景：这个仓库的散文部分（设计理由、诚实边界）质量很高，但所有会随时间漂移的
**数字和清单**几乎全错过：内建函数 16/21、模块 25/28、函数 306/359、编码器 44/43、
`lingc.c` 4596 行/实际 5000+、产物 186/198 …… 根因不是人粗心，是"手同步"。

这个脚本做两件事：
  1. 从源码量出唯一真源（模块、函数、内建、编码器、目标、契约条数、行数）；
  2. 按一张「文档里该出现哪个数字」的表去核对，不一致就红。

用法：
    python3 tools/doc_facts.py            # 打印真源 + 核对结果，退出码 0/1
    python3 tools/doc_facts.py --json     # 只打印真源（给别的工具用）

注意：它**不改文档**。核对到不一致时，人去看一眼再改 —— 自动改数字很容易把
一句正常的话改成错的（比如把「46 条」也当成编码器条数）。
"""
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINGC_C = os.path.join(ROOT, "src", "lingc.c")
RT_COMMON = os.path.join(ROOT, "rt", "common")
INTERFACE = os.path.join(ROOT, "rt", "INTERFACE.txt")


def _read(path):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def facts():
    src = _read(LINGC_C)
    lines = len(src.splitlines())        # 与编辑器/Get-Content 的口径一致（末尾换行不算多一行）
    encoders = len(re.findall(r"(?m)^static void (i_\w+)\s*\(", src))
    builtins = len(re.findall(r'"[A-Za-z_]+"\s*,\s*BI_\w+', src))
    # 目标表：g_targets[] 里的 name 字面量
    m = re.search(r"static const Target g_targets\[\]\s*=\s*\{(.*?)\n\};", src, re.S)
    targets = re.findall(r'\{\s*"([a-z]+)"', m.group(1)) if m else []

    mods = sorted(f for f in os.listdir(RT_COMMON) if f.endswith(".ling"))
    funcs = 0
    rt_lines = 0
    per_mod = {}
    for name in mods:
        text = _read(os.path.join(RT_COMMON, name))
        n = len(re.findall(r"(?m)^fn\s+\w+", text))
        per_mod[name[:-5]] = n
        funcs += n
        rt_lines += text.count("\n") + 1

    contract = [l.strip() for l in _read(INTERFACE).splitlines()
                if re.match(r"^\w+\(", l.strip())]

    return {
        "version": _read(os.path.join(ROOT, "VERSION")).strip(),
        "lingc_lines": lines,
        "encoders": encoders,
        "builtins": builtins,
        "targets": len(targets),
        "target_names": targets,
        "modules": len(mods),
        "functions": funcs,
        "rt_lines": rt_lines,
        "contract": len(contract),
        "per_module": per_mod,
        "enc_host_rows": _enc_host_rows(),
        "enc_dump_rows": _enc_dump_rows(),
    }


def _enc_dump_rows():
    """`lingc --dump-enc` 实际吐出多少条（enc_check.py 的动态用例表就是这个）。
    lingc 跑不起来（比如纯 POSIX 但没编译）时返回 0，核对处会当作「跳过」。"""
    import subprocess
    cand = os.environ.get("LINGC") or os.path.join(ROOT, "build", "lingc")
    for p in (cand, cand + ".exe"):
        if not os.path.exists(p):
            continue
        try:
            out = subprocess.run([p, "--dump-enc"], capture_output=True, timeout=30)
        except Exception:
            continue
        text = (out.stdout or b"").decode("utf-8", "replace")
        return len(re.findall(r"(?m)^[0-9a-fA-F]{8}\s", text))
    return 0


def _enc_host_rows():
    """enc_check_host.py 里的期望表有多少行（文档说「78 条」就对这个）。"""
    path = os.path.join(ROOT, "tools", "enc_check_host.py")
    if not os.path.exists(path):
        return 0
    return len(re.findall(r'(?m)^\s+\("', _read(path)))


# (文件, 正则, 取真源的键, 人话说明)。正则有多个捕获组时，键也用 tuple。
CHECKS = [
    ("README.md", r"内建函数只有\s*(\d+)\s*个", "builtins", "内建函数个数"),
    ("上手/README.md", r"标准库有\s*\*\*(\d+)\s*个模块、(\d+)\s*个函数\*\*",
     ("modules", "functions"), "标准库规模"),
    ("库API手册.md", r"共\s*\*\*(\d+)\*\*\s*个模块", "modules", "手册模块数"),
    ("库API手册.md", r"合计\s*\*\*(\d+)\*\*\s*个函数", "functions", "手册函数数"),
    ("docs/PIPELINE.md", r"src/lingc\.c（(\d+) 行，单文件）", "lingc_lines", "编译器行数"),
    ("docs/PIPELINE.md", r"rt/common/\*\.ling`?\s*共\s*(\d+)\s*行", "rt_lines", "运行时行数"),
    ("docs/PIPELINE.md", r"(\d+) 个 `i_\*` 编码函数", "encoders", "编码器条数"),
    # 编码对照的「条数」其实是两个不同的东西，文档里曾出现三个数字：
    #   46 = `lingc --dump-enc` 吐出的条数（enc_check.py 拿它当动态用例表）
    #   78 = tools/enc_check_host.py 手写期望表的行数（72 条编码唯一，6 条重复覆盖）
    #   66 = 从没存在过的数字（旧 README 的笔误）
    ("docs/PIPELINE.md", r"（(\d+) 条覆盖了常用指令形状）", "enc_dump_rows", "编码对照条数(dump-enc)"),
    ("bootstrap/README.md", r"把 (\d+) 条编码逐位核对", "enc_host_rows", "宿主编码表条数"),
    # SPEC 头部版本号必须跟 VERSION 一致 —— 别再出现「规范 v1.2 / 版本 1.7」。
    ("docs/SPEC.md", r"# 翎 \(Ling\) 语言规范 v([\d.]+)", "version", "SPEC 版本号"),
    # ABI.md 没有复述契约条数（只说"契约在 rt/INTERFACE.txt"），所以这里不核对它 ——
    # 少一处手写数字，就少一处会过期的数字。
]


def main():
    f = facts()
    if "--json" in sys.argv:
        print(json.dumps(f, ensure_ascii=False, indent=2))
        return 0

    print("源码量出来的真源：")
    print("  src/lingc.c        %d 行" % f["lingc_lines"])
    print("  编码器 i_*          %d 个" % f["encoders"])
    print("  内建函数            %d 个" % f["builtins"])
    print("  目标                %d 个：%s" % (f["targets"], " ".join(f["target_names"])))
    print("  rt/common 模块      %d 个" % f["modules"])
    print("  rt/common 函数      %d 个" % f["functions"])
    print("  rt/common 行数      %d 行" % f["rt_lines"])
    print("  后端契约            %d 条" % f["contract"])
    print("")
    print("文档核对：")
    bad = 0
    skip = 0
    for path, pat, key, what in CHECKS:
        full = os.path.join(os.path.dirname(ROOT), path) if not os.path.exists(
            os.path.join(ROOT, path)) else os.path.join(ROOT, path)
        if not os.path.exists(full):
            print("  SKIP %-22s 文件不存在：%s" % (what, path))
            skip += 1
            continue
        text = _read(full)
        m = re.search(pat, text)
        if not m:
            print("  SKIP %-22s %s 里没找到「%s」" % (what, path, pat))
            skip += 1
            continue
        # 数字项按 int 比；SPEC 版本号这种是字符串，按原样比
        if key == "version":
            got = (m.group(1),)
            want = (f["version"],)
        else:
            got = tuple(int(x) for x in m.groups())
            want = tuple(f[k] for k in key) if isinstance(key, tuple) else (f[key],)
        if got == want:
            print("  OK   %-22s %s = %s" % (what, path, "/".join(str(x) for x in got)))
        else:
            bad += 1
            print("  FAIL %-22s %s 写的是 %s，真源是 %s"
                  % (what, path, "/".join(str(x) for x in got), "/".join(str(x) for x in want)))
    print("")
    if bad == 0:
        print("DOCFACTS=PASS  文档数字与源码一致（核对 %d 项，跳过 %d 项）"
              % (len(CHECKS) - skip, skip))
        return 0
    print("DOCFACTS=FAIL  %d 项数字过期（改文档，或改 CHECKS 里那条正则）" % bad)
    return 1


if __name__ == "__main__":
    sys.exit(main())
