#!/bin/sh
# 一键启动「翎 · 写代码」网页 IDE
#   用法：sh 启动.sh      （在终端里跑这一条就行）
# 手机本地服务：http://127.0.0.1:8788（只监听本机，不对外网开放）
D=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
pkill -f "$D/ide.py" 2>/dev/null
sleep 1
nohup python3 "$D/ide.py" > /tmp/ling-ide.log 2>&1 &
sleep 2
cat /tmp/ling-ide.log
# 编译器若在无执行位的共享存储上，ide.py 会自动把它拷到可执行目录再跑
minis-open http://127.0.0.1:8788 2>/dev/null \
  || xdg-open http://127.0.0.1:8788 2>/dev/null \
  || am start -a android.intent.action.VIEW -d http://127.0.0.1:8788 2>/dev/null \
  || echo "打不开就手动访问 http://127.0.0.1:8788"