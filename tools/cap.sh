#!/bin/sh
# cap.sh — PRoot 下 timeout 不可用（信号不转发），改用「后台跑 + 轮询 + kill -9」
# 用法：cap.sh <秒数> <命令...>
LIM=${1}; shift
"$@" > /tmp/cap.log 2>&1 &
pid=$!
i=0
while [ $i -lt "$LIM" ]; do
    kill -0 "$pid" 2>/dev/null || break
    sleep 1
    i=$((i+1))
done
if kill -0 "$pid" 2>/dev/null; then
    kill -9 "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    echo "CAP=TIMEOUT（${LIM}s 未结束）"
    head -3 /tmp/cap.log
    exit 124
fi
wait "$pid" 2>/dev/null
rc=$?
echo "CAP=OK rc=$rc"
tail -3 /tmp/cap.log
exit $rc
