#!/bin/sh
# fuzz_cjk.sh — 中文形式的词法边界模糊测试。
# ※ 「」 的 → 这些多字节记号按字节截断时最容易切错，这里专轰它们：
# 要么编过，要么给人话错误，段错误/卡住/静默接受都是 bug。
N=${N:-200}
export LING_HOME=${LING_HOME:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/rt}
exec python3 "$(dirname -- "$0")/../tools/fuzz_cjk.py"
