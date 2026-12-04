#!/bin/sh
# fuzz.sh — 变异模糊测试：畸形源码必须「带说明地拒绝」，段错误/卡住/静默接受都是 bug。
N=${N:-60}
export LING_HOME=${LING_HOME:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/rt}
exec python3 "$(dirname -- "$0")/../tools/fuzz_syntax.py" "$N"
