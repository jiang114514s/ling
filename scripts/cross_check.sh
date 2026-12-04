#!/bin/sh
# cross_check.sh — 同一份翎源码，在 WrenOS(QEMU) 与 Linux/Android(本机) 上跑，
# 用户输出必须逐字节相同。程序自己打印 @@LING-BEGIN@@ / @@LING-END@@ 两个哨兵，
# 这样内核的串口噪声、别的任务的输出都不会混进比对范围。
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
PROG=${1:-$R/tests/suite.ling}
export WREN_ONLY=1
TIMEOUT=${TIMEOUT:-75}
sh "$R/scripts/wrenos-run.sh" "$PROG" > /tmp/ling_cross_boot.log 2>&1 || true
python3 - <<'PY'
import re
log = open('/tmp/ling_wren_serial.log', encoding='utf-8', errors='replace').read().splitlines()
out, keep = [], False
for l in log:
    t = l.replace('\r', '').strip()
    if t == '@@LING-BEGIN@@':
        keep = True
        out.append(t)
        continue
    if t == '@@LING-END@@':
        keep = False
        out.append(t)
        break
    if keep:
        out.append(l.replace('\r', '').rstrip('\x00'))
open('/tmp/ling_suite.wrenos.txt', 'w').write('\n'.join(out) + '\n')
print("WrenOS 侧抓到 %d 行（含哨兵）" % len(out))
PY
. "$R/scripts/lingc_path.sh"
export LING_HOME=$R/rt
"$LINGC" -t linux -o /tmp/ling_cross_linux "$PROG" >/dev/null
/tmp/ling_cross_linux > /tmp/ling_suite.linux.raw < /dev/null || true
awk '/@@LING-BEGIN@@/{k=1} k{print} /@@LING-END@@/{exit}' /tmp/ling_suite.linux.raw > /tmp/ling_suite.linux.txt
echo "Linux 侧行数：$(wc -l < /tmp/ling_suite.linux.txt)"
if diff -u /tmp/ling_suite.linux.txt /tmp/ling_suite.wrenos.txt > /tmp/ling_suite.diff 2>&1; then
    echo "CROSS=PASS 两个系统输出逐字一致"
else
    echo "CROSS=DIFF 有差异："; head -30 /tmp/ling_suite.diff; exit 1
fi
