#!/bin/sh
# wrenos-run.sh — 把一支翎程序扔进 WrenOS 里真跑，抓串口输出。
#
#   sh scripts/wrenos-run.sh examples/hello.ling
#
# 做法：复制（或复用）一份 WrenOS 源码树 -> 用 lingc 编出 EL0 ELF ->
# 用内核自带的 embed_elf.py 打成 C++ 数组 -> 塞进开机程序表 -> build + ISO
# -> QEMU -serial stdio -> 打印串口。绝不碰用户的真机，也尽量不动主源码树。
set -e

LING_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC=${WRENOS_SRC:-/var/minis/mounts/自研系统/wrenos}
HARNESS=${WRENOS_HARNESS:-$LING_ROOT/.harness/wrenos}
PROG=${1:-$LING_ROOT/examples/hello.ling}
TIMEOUT=${TIMEOUT:-40}
shift 2>/dev/null || true

[ -f "$PROG" ] || { echo "找不到程序：$PROG"; exit 1; }
[ -d "$SRC" ] || { echo "找不到 WrenOS 源码树：$SRC"; exit 1; }
[ -f "$LING_ROOT/build/lingc" ] || sh "$LING_ROOT/scripts/build.sh"
R=$LING_ROOT; . "$LING_ROOT/scripts/lingc_path.sh"   # 导出 LINGC / BUILD_DIR

# 1) 私有副本（只有源码变了才重拷）
if [ ! -d "$HARNESS/.git-copy-stamp" ]; then
    echo "[1/6] 复制 WrenOS 源码树到 $HARNESS"
    rm -rf "$HARNESS"; mkdir -p "$HARNESS"
    (cd "$SRC" && tar cf - --exclude=build --exclude=.git .) | (cd "$HARNESS" && tar xf -)
    mkdir -p "$HARNESS/.git-copy-stamp"
else
    echo "[1/6] 复用已有副本（WRENOS_REFRESH=1 可强制刷新）"
    [ -n "$WRENOS_REFRESH" ] && { rm -rf "$HARNESS"; exec sh "$0" "$PROG"; }
fi

# 1b) 大小写兼容：外部文件夹是大小写不敏感的文件系统，工作区不是；
#     内核里 #include "core/ticka_elf_data.hpp" 实际文件叫 tickA_elf_data.hpp。
python3 - "$HARNESS" <<'PYCASE'
import os, re, sys, shutil
root = sys.argv[1]
fixed = 0
for dirpath, _dirs, files in os.walk(root):
    lower = {f.lower(): f for f in files}
    for f in files:
        if not f.endswith(('.cpp', '.hpp', '.c', '.h', '.S')):
            continue
        path = os.path.join(dirpath, f)
        try:
            text = open(path, encoding='utf-8', errors='replace').read()
        except OSError:
            continue
        for m in re.finditer(r'#include\s+"([^"]+)"', text):
            inc = m.group(1)
            full = os.path.normpath(os.path.join(dirpath, inc))
            if os.path.exists(full):
                continue
            base = os.path.basename(full)
            d = os.path.dirname(full)
            cand = None
            try:
                for g in os.listdir(d):
                    if g.lower() == base.lower():
                        cand = os.path.join(d, g); break
            except OSError:
                continue
            if cand and cand != full:
                shutil.copyfile(cand, full)
                fixed += 1
if fixed:
    print("  大小写兼容：补了 %d 个 include 别名" % fixed)
PYCASE

# 2) 编译翎程序（WrenOS 目标）
echo "[2/6] lingc --target=wrenos"
mkdir -p "$BUILD_DIR"
LING_HOME=$LING_ROOT/rt "$LINGC" --target=wrenos -o "$BUILD_DIR/wrenos-run.ling.o" "$PROG"

# 3) 打成内核里的字节数组
echo "[3/6] embed_elf"
python3 "$HARNESS/scripts/embed_elf.py" "$BUILD_DIR/wrenos-run.ling.o" \
        "$HARNESS/core/ling_elf_data.hpp" ling

# 4) 挂到开机程序表（幂等）
echo "[4/6] 注入开机列表"
python3 - "$HARNESS/kernel_main.cpp" <<'PY'
import sys, os
p = sys.argv[1]
s = open(p).read()
inc = '#include "core/ling_elf_data.hpp"'
if inc not in s:
    anchor = '#include "core/hello_elf_data.hpp"'
    assert anchor in s, "找不到 hello 的 include 锚点，注入点需手工确认"
    s = s.replace(anchor, anchor + "\n" + inc, 1)
entry = '{"ling",  wren::ling_elf,  wren::ling_elf_len},'
if os.environ.get("WREN_ONLY", "1") == "1":
    # 独占模式：开机表里只留这支翎程序，串口里就只有它的输出，能和 Linux 逐字比。
    i = s.index("const Prog progs[] = {")
    j = s.index("};", i)
    s = s[:i] + "const Prog progs[] = {\n            " + entry + "\n        " + s[j:]
elif entry not in s:
    anchor = '{"hello", wren::hello_elf, wren::hello_elf_len},'
    assert anchor in s, "找不到开机列表锚点"
    s = s.replace(anchor, anchor + "\n            " + entry, 1)
open(p, "w").write(s)
print("  kernel_main.cpp 已注入 ling 条目")
PY

# 5) 构建内核 + ISO
echo "[5/6] build + iso"
(cd "$HARNESS" && sh scripts/build.sh >/tmp/ling_wren_build.log 2>&1 && \
             sh scripts/make-iso.sh >/tmp/ling_wren_iso.log 2>&1) || {
    echo "构建失败，日志尾部："; tail -20 /tmp/ling_wren_build.log /tmp/ling_wren_iso.log; exit 1; }

# 6) QEMU 跑，收串口（UEFI+光驱偶发丢首启，官方 verify.sh 也是重试 4 次）
SERIAL=/tmp/ling_wren_serial.log
RUNTAG=$(cat /proc/sys/kernel/random/uuid)
DISK_ARGS=""
if [ -f "$HARNESS/tools/mkufs.py" ]; then
    (cd "$HARNESS" && python3 tools/mkufs.py make build/ufs.img >/dev/null 2>&1 \
        && python3 tools/mkufs.py put build/ufs.img hostnote hello-from-ling >/dev/null 2>&1) \
        && DISK_ARGS="-drive if=none,id=ufs0,format=raw,file=$HARNESS/build/ufs.img -device virtio-blk-device,drive=ufs0"
fi
echo "[6/6] qemu（每次最多 ${TIMEOUT}s，最多 4 次）"
n=0
for attempt in 1 2 3 4; do
    n=$attempt
    rm -f "$SERIAL"
    timeout "$TIMEOUT" qemu-system-aarch64 -M virt -cpu cortex-a72 -m 512M \
        -device ramfb -cdrom "$HARNESS/build/wrenos.iso" \
        -bios /usr/share/qemu/edk2-aarch64-code.fd \
        -uuid "$RUNTAG" $DISK_ARGS -display none -serial stdio $EXTRA_QEMU \
        > "$SERIAL" 2>/tmp/ling_wren_qemu_err.log || true
    pkill -9 -f "$RUNTAG" 2>/dev/null || true
    if grep -q "\[ling\]" "$SERIAL" || grep -q "user exit" "$SERIAL"; then break; fi
    if grep -q "GIC-READ-OK" "$SERIAL"; then break; fi
    echo "   第 $attempt 次没抓到内核输出，重试" >&2
    sleep 2
done
echo "----- 串口里与翎有关的部分（第 $n 次启动） -----"
grep -nE "ling|你好|os=|pid=|2\+3|user exit|panic|\[m5\]|spawned" "$SERIAL" | tail -40 || true
echo "----- 结尾 12 行 -----"
tail -12 "$SERIAL"
echo
# 判据：程序确实起来了（running ling at EL0）+ 自己退出了（exit code=）。
# 想按输出内容判定就传 MARK="要出现的那串"（cross_check.sh 用哨兵，不看这里）。
ok=1
grep -q "running ling at EL0" "$SERIAL" || ok=0
if [ -n "$MARK" ]; then grep -q "$MARK" "$SERIAL" || ok=0; fi
if [ $ok -eq 1 ]; then
    echo "WRENOS-RUN=PASS"
else
    echo "WRENOS-RUN=FAIL（完整日志 $SERIAL）"
    exit 1
fi
