#!/bin/sh
# release.sh — 出软件版本。全绿才准发布，红就拒绝。
#
#   sh scripts/release.sh            # 用 VERSION 文件里的版本号
#   sh scripts/release.sh 1.2.0     # 指定版本号并写回 VERSION
#
# 产出（默认 ../releases/，可用 RELEASE_DIR 覆盖）：
#   ling-v<ver>-src.tar.gz              源码包（含全部文档与测试）
#   ling-v<ver>-aarch64-linux.tar.gz    可执行包（lingc + 运行时 + 示例 + 自检脚本）
#   SHA256SUMS.txt                      两个包的校验和
#   RELEASE-NOTES.md                    本次版本说明（取自 CHANGELOG.md 顶部）
set -e
R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${RELEASE_DIR:-$R/../releases}
VER=${1:-$(cat "$R/VERSION" 2>/dev/null || echo "")}

case "$VER" in
  [0-9].[0-9].[0-9]*) : ;;
  *) echo "版本号非法：'$VER'（要 x.y.z，或先把它写进 VERSION 文件）"; exit 1 ;;
esac

echo "== 翎 发布 v$VER =="
[ -n "$1" ] && printf '%s\n' "$VER" > "$R/VERSION"

echo "[1/6] 完整回归（任何一条红就不发布）"
sh "$R/scripts/build.sh"                     # 编译器 + 机器码编码对照 + 后端契约
export LING_HOME=$R/rt
sh "$R/tests/run.sh" | tail -4
sh "$R/tests/cli.sh" | tail -2
sh "$R/tests/fuzz.sh" 2>&1 | tail -2
sh "$R/tests/fuzz_cjk.sh" 2>&1 | tail -2
sh "$R/tests/probe_cjk.sh" 2>&1 | tail -2
python3 "$R/tools/fuzz_lead.py" 200 2>&1 | tail -2
python3 "$R/tools/doc_check.py" 2>&1 | tail -2
# 上手指南与仓库同级（../上手）——它同样是用户照着敲的东西，一样要能编过
[ -f "$R/../上手/README.md" ] && python3 "$R/tools/doc_check.py" "$R/../上手" 2>&1 | tail -2
sh "$R/tools/prove_direct.sh" 2>&1 | tail -2
sh "$R/bootstrap/run.sh" 2>&1 | tail -2
python3 "$R/tools/fuzz_bootstrap.py" 120 2>&1 | tail -2
# 库 API 手册必须跟源码同步：改了 rt/common 却忘了重新生成，这里直接拦住。
# （手册是生成物，但它是用户唯一的 API 索引 —— 停在旧版本等于文档说谎。）
python3 "$R/tools/gen_api_doc.py" > /dev/null 2>&1 || {
    echo "RELEASE=REFUSED（库API手册生成失败）"; exit 1; }
python3 "$R/tools/doc_facts.py" 2>&1 | tail -2 || {
    echo "RELEASE=REFUSED（文档里的数字与源码不一致）"; exit 1; }
if command -v qemu-system-aarch64 >/dev/null 2>&1 && [ -n "${WRENOS_SRC:-}" ] && [ -d "$WRENOS_SRC" ]; then
    echo "      WrenOS(QEMU) 逐字比对："
    for prog in tests/suite.ling examples/tour_cn.ling examples/tour_lead.ling; do
        sh "$R/scripts/cross_check.sh" "$prog" | tail -2 || {
            echo "RELEASE=REFUSED（WrenOS 与本机输出不一致：$prog）"; exit 1; }
    done
else
    echo "      跳过 WrenOS 比对（没有 qemu 或 WrenOS 源码树）"
fi

# 手机共享存储不带执行位：打包与自检必须在能执行的目录里做，
# 只有最终的 tar.gz / 校验和 / 说明 才搬回 OUT。
WORK=${TMPDIR:-/tmp}/ling-release
STAGE="$WORK/ling-v$VER"
rm -rf "$STAGE"; mkdir -p "$STAGE"

echo "[2/6] 组装可执行包"
mkdir -p "$STAGE/bin" "$STAGE/rt" "$STAGE/examples" "$STAGE/tests" "$STAGE/docs" "$STAGE/tools" "$STAGE/scripts" "$STAGE/pkgs"
cp "$R/build/lingc" "$STAGE/bin/lingc" 2>/dev/null || cp "$(command -v lingc)" "$STAGE/bin/lingc"
cp "$R/bin/ling" "$STAGE/bin/ling"
cp -r "$R/rt/." "$STAGE/rt/"
cp -r "$R/examples/." "$STAGE/examples/"
cp -r "$R/src" "$STAGE/" 2>/dev/null || true   # 带上源码，包里也能自我重建
cp -r "$R/tests/." "$STAGE/tests/"
cp -r "$R/docs/." "$STAGE/docs/"
cp -r "$R/tools/." "$STAGE/tools/"
cp -r "$R/scripts/." "$STAGE/scripts/"
cp -r "$R/pkgs/." "$STAGE/pkgs/"
cp "$R/README.md" "$R/CHANGELOG.md" "$R/VERSION" "$STAGE/" 2>/dev/null || cp "$R/README.md" "$STAGE/"
# 包里的 ling/lingc 要能直接跑：LING_HOME 先看环境变量，否则用脚本自己所在目录旁边的 rt/
python3 - "$STAGE" <<'PY'
import sys, os, re
stage = sys.argv[1]
p = os.path.join(stage, 'bin', 'ling')
s = open(p).read()
s = s.replace('R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)',
              'R=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)\n'
              'export LINGC=${LINGC:-$R/bin/lingc}')
open(p, 'w').write(s)
PY
chmod 755 "$STAGE/bin/lingc" "$STAGE/bin/ling" 2>/dev/null || true
printf '%s\n' "$VER" > "$STAGE/VERSION"

echo "[3/6] 版本自检（包里的 lingc 必须报同一个版本号）"
"$STAGE/bin/lingc" --version | sed 's/^/      /'
got=$("$STAGE/bin/lingc" --version | awk '{print $NF}')
[ "$got" = "翎" ] && got=$("$STAGE/bin/lingc" --version | tail -c 8 | tr -d ' \n')
case "$got" in *"$VER") : ;; *) echo "      版本不一致：$got"; exit 1 ;; esac
# 自检程序要**显式** import 它用到的每个模块：以前只 import "io"，靠着 io 顺带
# 拉进来的 str 才编得过 —— 一旦 io 的依赖变了，这条自检会以"看不懂的报错"挂掉，
# 而不是告诉我们真正的原因。另外这里用 -t linux：android 与 linux 共用同一个后端，
# 而 linux 在任何 aarch64 Linux 上都能跑。
printf 'import "io"\nimport "str"\nfn main() -> int { io.println(ling_version()) io.println("deps行数=" + str.num(str.count_of(ling_deps(), 10))) return 0 }\n' \
    > "$STAGE/.selftest.ling"
LING_HOME="$STAGE/rt" "$STAGE/bin/lingc" -t linux -o "$STAGE/.selftest" "$STAGE/.selftest.ling" >/dev/null
"$STAGE/.selftest" | sed 's/^/      /'
rm -f "$STAGE/.selftest" "$STAGE/.selftest.ling"

echo "[4/6] 打压缩包"
cd "$WORK"
rm -f "ling-v$VER-aarch64-linux.tar.gz" "ling-v$VER-src.tar.gz"
tar czf "ling-v$VER-aarch64-linux.tar.gz" "ling-v$VER"
# 源码包：从项目根打，排除构建产物与私有副本目录
tar czf "ling-v$VER-src.tar.gz" -C "$R" --exclude=./.harness --exclude=./build --exclude=./.git .

echo "[5/6] 校验与说明"
sha256sum "ling-v$VER-aarch64-linux.tar.gz" "ling-v$VER-src.tar.gz" | tee "SHA256SUMS.txt" "SHA256SUMS-v$VER.txt" >/dev/null
python3 - "$R/CHANGELOG.md" "$WORK/RELEASE-NOTES.md" "$VER" <<'PY'
import sys
src, dst, ver = sys.argv[1], sys.argv[2], sys.argv[3]
lines = open(src, encoding='utf-8').read().split('\n')
out, grab = [], False
for l in lines:
    if l.startswith('## '):
        if grab:
            break
        if l.startswith('## v%s' % ver):
            grab = True
    if grab:
        out.append(l)
head = ["# 翎 (Ling) v%s 发布说明" % ver,
        "",
        "获取与校验：",
        "```sh",
        "sha256sum -c SHA256SUMS.txt",
        "tar xzf ling-v%s-aarch64-linux.tar.gz" % ver,
        "export PATH=$PWD/ling-v%s/bin:$PATH LING_HOME=$PWD/ling-v%s/rt" % (ver, ver),
        "ling run ling-v%s/examples/hello.ling" % ver,
        "```",
        ""]
open(dst, 'w', encoding='utf-8').write('\n'.join(head + out) + "\n")
open(dst.replace('RELEASE-NOTES.md', 'RELEASE-NOTES-v%s.md' % ver), 'w', encoding='utf-8').write('\n'.join(head + out) + "\n")
PY
ls -la "$OUT" | sed 's/^/      /'

echo "[6/6] 搬回发布目录 + git 打标"
mkdir -p "$OUT"
rm -rf "$OUT/ling-v$VER"          # 清掉早期版本留在共享存储上的散装目录
cp -f "$WORK"/ling-v$VER-*.tar.gz "$WORK"/SHA256SUMS*.txt "$WORK"/RELEASE-NOTES*.md "$OUT/" 2>/dev/null \
  || { mkdir -p "$WORK"; ( cd "$WORK" && sha256sum "ling-v$VER-aarch64-linux.tar.gz" "ling-v$VER-src.tar.gz" > SHA256SUMS.txt ); \
       cp -f "$WORK/ling-v$VER-aarch64-linux.tar.gz" "$WORK/ling-v$VER-src.tar.gz" "$WORK/SHA256SUMS.txt" "$OUT/"; }
ls -la "$OUT" | tail -6 | sed 's/^/      /'
if [ -d "$R/.git" ] && command -v git >/dev/null 2>&1; then
    cd "$R"
    git add -A >/dev/null 2>&1 || true
    git commit -qm "release v$VER" >/dev/null 2>&1 || true
    git tag -f "v$VER" -m "翎 v$VER" >/dev/null 2>&1 && echo "      已打 tag v$VER"
else
    echo "      （$R 不是 git 仓库，跳过打标）"
fi
echo "      解包自检（干净目录里按 RELEASE-NOTES 跑一遍）"
PROBE="$WORK/probe"
rm -rf "$PROBE"; mkdir -p "$PROBE"
( cd "$PROBE" && tar xzf "$WORK/ling-v$VER-aarch64-linux.tar.gz" \
    && export PATH="$PROBE/ling-v$VER/bin:$PATH" LING_HOME="$PROBE/ling-v$VER/rt" \
    && ling version 2>&1 | sed 's/^/        /' \
    && ( cd "ling-v$VER" && ling run examples/hello.ling 2>&1 | tail -2 | sed 's/^/        /' ) ) \
    || { echo "RELEASE=REFUSED（发行包解包自检失败）"; exit 1; }

python3 - "$OUT" "$VER" <<'PY'
import sys, os, re
out, ver = sys.argv[1], sys.argv[2]
rows = []
for f in sorted(os.listdir(out)):
    m = re.match(r'ling-v(\d+\.\d+\.\d+)-(src|aarch64-linux)\.tar\.gz$', f)
    if m:
        rows.append((m.group(1), m.group(2), f, os.path.getsize(os.path.join(out, f))))
lines = ["# 翎 (Ling) 发布索引", "", "| 版本 | 包 | 文件 | 大小 |", "|---|---|---|---|"]
for v, kind, f, sz in sorted(rows, reverse=True):
    lines.append("| v%s | %s | `%s` | %d KiB |" % (v, kind, f, sz // 1024))
lines += ["", "校验：`sha256sum -c SHA256SUMS-v<版本>.txt`",
          "最新一次说明：`RELEASE-NOTES.md`；各版本：`RELEASE-NOTES-v<版本>.md`", ""]
open(os.path.join(out, 'INDEX.md'), 'w', encoding='utf-8').write('\n'.join(lines))
print("      已更新 releases/INDEX.md")
PY

echo "RELEASE=PASS  产物在 $OUT"
