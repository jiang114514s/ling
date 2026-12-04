#!/usr/bin/env python3
"""fuzz_cjk.py — 专轰中文形式词法路径的变异模糊测试。
新加的多字节处理（※ 「」 的 → 。；，、：（）【】）是最容易切错字节的地方：
这里按字节随机截断/拼接这些记号，要求编译器要么编过、要么给出人话错误，
绝不允许段错误、卡死、或崩在非诊断路径上。
"""
import os, random, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINGC = os.environ.get("LINGC") or os.path.join(ROOT, "build", "lingc")
if not os.path.exists(LINGC) or subprocess.run([LINGC, "--version"], capture_output=True).returncode:
    for c in ("/usr/local/bin/lingc", os.path.join(tempfile.gettempdir(), "ling-build", "lingc")):
        if os.path.exists(c) and subprocess.run([c, "--version"], capture_output=True).returncode == 0:
            LINGC = c
            break

SEED = '''※ 中文形式种子
引入 "io"
引入 "str"

类型 书 = 结构 { 书名：文本、页数：整数 }

函数 加一（x：整数）→ 整数 { 返回 x + 1 }

函数 main（）→ 整数 {
    可变 书1：书
    书1 的 书名 = 「将进酒」
    书1 的 页数 = 128
    设 数 = 加一（41）
    如果 数 > 0 与 真 { io.println（数） }
    io.println(书1 的 书名)
    返回 0
}
'''

# 中文形式记号（按 UTF-8 字节切碎用）
TOKENS = ["※", "「", "」", "的", "→", "。", "；", "，", "、", "：",
          "（", "）", "【", "】", "函数", "设", "可变", "如果", "否则",
          "当", "循", "于", "步", "返回", "类型", "结构", "引入",
          "真", "假", "空", "与", "或", "非", "整数", "文本", "布尔", "无"]

def mutate(text, rng):
    """返回 bytes —— 故意保留残缺的多字节序列，这才测得到词法器的边界。"""
    kind = rng.randrange(7)
    b = bytearray(text.encode("utf-8"))
    if not b:
        return bytes(b)
    if kind == 0:                       # 随机砍掉尾部
        return bytes(b[:rng.randrange(len(b))])
    if kind == 1:                       # 随机删一段字节（可能切断多字节）
        i = rng.randrange(len(b)); n = rng.randrange(1, 4)
        del b[i:i+n]
        return bytes(b)
    if kind == 2:                       # 插入一个完整记号
        t = rng.choice(TOKENS).encode("utf-8")
        i = rng.randrange(len(b))
        return bytes(b[:i]) + t + bytes(b[i:])
    if kind == 3:                       # 插半个记号（只留首字节）→ 残缺 UTF-8
        t = rng.choice(TOKENS).encode("utf-8")[:1]
        i = rng.randrange(len(b))
        return bytes(b[:i]) + t + bytes(b[i:])
    if kind == 4:                       # 插两个字节的残缺记号
        t = rng.choice(TOKENS).encode("utf-8")[:2]
        i = rng.randrange(len(b))
        return bytes(b[:i]) + t + bytes(b[i:])
    if kind == 5:                       # 把一个记号重复多次
        t = rng.choice(TOKENS).encode("utf-8") * rng.randrange(2, 8)
        i = rng.randrange(len(b))
        return bytes(b[:i]) + t + bytes(b[i:])
    # 末尾追加残缺多字节序列（最常见的截断位置）
    t = rng.choice(TOKENS).encode("utf-8")
    return bytes(b) + t[:rng.randrange(1, len(t) + 1)]

def main():
    n = int(os.environ.get("FUZZ_N", "200"))
    rng = random.Random(20260917)
    tmpdir = tempfile.mkdtemp(prefix="lingcjk")
    ok = rejected = segv = hang = weird = 0
    for k in range(n):
        src = mutate(SEED, rng)
        p = os.path.join(tmpdir, "m%d.ling" % k)
        with open(p, "wb") as f:            # 按字节写：残缺序列原样喂给词法器
            f.write(src)
        try:
            r = subprocess.run([LINGC, "-t", "linux", "-o", p + ".o", p],
                               capture_output=True, timeout=5,
                               env=dict(os.environ, LING_HOME=os.path.join(ROOT, "rt")))
        except subprocess.TimeoutExpired:
            hang += 1
            print("HANG  例 %d" % k)
            continue
        out = (r.stderr or r.stdout).decode("utf-8", "replace")
        if r.returncode == 0:
            ok += 1
        elif r.returncode < 0:
            segv += 1
            print("SEGV  例 %d 信号 %d" % (k, -r.returncode))
            open("/tmp/fuzz_cjk_crash_%d.ling" % k, "wb").write(src)
        elif r.returncode in (1, 101, 102, 105):
            rejected += 1
        else:
            weird += 1
            print("WEIRD 例 %d 退出码 %d: %s" % (k, r.returncode,
                  out.strip().split("\n")[0][:100]))
            open("/tmp/fuzz_cjk_weird_%d.ling" % k, "wb").write(src)
    print()
    print("FUZZ-CJK: %d 例  编过=%d 正确拒绝=%d 段错误=%d 卡住=%d 异常=%d"
          % (n, ok, rejected, segv, hang, weird))
    print("FUZZ-CJK=%s" % ("PASS" if segv == 0 and hang == 0 and weird == 0 else "FAIL"))
    return 1 if (segv or hang or weird) else 0

if __name__ == "__main__":
    sys.exit(main())
