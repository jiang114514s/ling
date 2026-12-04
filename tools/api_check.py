#!/usr/bin/env python3
"""api_check.py — 校验每个系统后端都实现了 rt/INTERFACE.txt 里的契约。"""
import re, sys, os
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
want = {}
for line in open(os.path.join(root, 'rt', 'INTERFACE.txt'), encoding='utf-8'):
    line = line.strip()
    if not line or line.startswith('#'):
        continue
    m = re.match(r'([A-Za-z_][\w]*)\((\d+)\)', line)
    if m:
        want[m.group(1)] = int(m.group(2))
bad = 0
for b in sorted(os.listdir(os.path.join(root, 'rt'))):
    d = os.path.join(root, 'rt', b)
    f = os.path.join(d, 'sys.ling')
    if not os.path.isfile(f):
        continue
    have = {}
    for line in open(f, encoding='utf-8'):
        m = re.match(r'\s*fn\s+([A-Za-z_]\w*)\(([^)]*)\)', line)
        if m:
            n = len([a for a in m.group(2).split(',') if a.strip()])
            have[m.group(1)] = n
    miss = [k for k, v in want.items() if k not in have]
    wrong = [f"{k}(有 {have[k]} / 需 {v})" for k, v in want.items() if k in have and have[k] != v]
    if miss or wrong:
        bad += 1
        print(f"FAIL {b}: 缺失={miss or '无'} 签名不符={wrong or '无'}")
    else:
        print(f"OK   {b}: {len(want)} 个接口全部对齐")
sys.exit(1 if bad else 0)
