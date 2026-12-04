#!/bin/sh
export LING_HOME=/var/minis/mounts/语言/ling/rt
LG=/tmp/lingc-static2; RUN=/tmp/lingrun; D=/tmp/libcheck
mkdir -p $D; pass=0; fail=0

t() {
  name="$1"; src="$2"; want="$3"
  printf '%s' "$src" > $D/t.ling
  if ! $LG -t android --base=0x300000000 -o $D/t.elf $D/t.ling >$D/t.log 2>&1; then
    echo "❌ $name  [编译] $(grep -m1 '翎:' $D/t.log | sed 's/.*翎/翎/' | head -c 100)"; fail=$((fail+1)); return
  fi
  got=$($RUN --elf $D/t.elf 2>&1 | tr '\n' '|')
  if [ -z "$want" ]; then echo "   $name → $got"; pass=$((pass+1)); return; fi
  case "$got" in
    $want*) echo "✅ $name → $got"; pass=$((pass+1));;
    *) echo "❌ $name → 期望[$want] 实际[$got]"; fail=$((fail+1));;
  esac
}

echo "═══ map 哈希表（键是 int！）═══"
t "new/put/get/get_or/has/len" '> io
> map

= main() int
  @ m *map.Map = map.new(16)
  ! map.put(m, 1, 100)
  ! map.put(m, 2, 200)
  ! io.println(map.len(m))
  ! io.println(map.get(m, 1))
  ! io.println(map.get_or(m, 9, -1))
  ! io.println(map.has(m, 2))
  ^ 0
' '2|100|-1|true|'

echo "═══ bytes 字节缓冲 ═══"
t "new/put/put_str/len/to_str" '> io
> bytes
> str

= main() int
  @ b *bytes.Buf = bytes.new(16)
  ! bytes.put(b, 65)
  ! bytes.put_str(b, "BC")
  ! io.println(bytes.len(b))
  ! io.println(bytes.to_str(b))
  ! io.println(bytes.at(b, 0))
  ^ 0
' '3|ABC|65|'

echo "═══ fmt 格式化（没有 sprintf！）═══"
t "kv/pad/line/join_nums" '> io
> fmt
> list

= main() int
  ! io.println(fmt.kv("x", 7))
  ! io.println(fmt.line(5))
  @ l *list.List = list.new(4)
  ! list.push(l, 1)
  ! list.push(l, 2)
  ! io.println(fmt.join_nums(l, "-"))
  ^ 0
' 'x=7|-----|1-2|'

echo "═══ sort 排序（排的是 list！）═══"
t "sort 升序" '> io
> sort
> list

= main() int
  @ l *list.List = list.new(8)
  ! list.push(l, 5)
  ! list.push(l, 2)
  ! list.push(l, 8)
  ! list.push(l, 1)
  ! sort.sort(l, sort.cmp_int)
  ! io.println(list.get(l, 0))
  ! io.println(list.get(l, 3))
  ^ 0
' '1|8|'

echo "═══ path 路径 ═══"
t "join/basename/dirname/ext/stem" '> io
> path
> str

= main() int
  ! io.println(path.join("/a", "b"))
  ! io.println(path.basename("/x/y/z.txt"))
  ! io.println(path.dirname("/x/y/z.txt"))
  ! io.println(path.ext("/x/y/z.txt"))
  ! io.println(path.stem("/x/y/z.txt"))
  ^ 0
' '/a/b|z.txt|/x/y|.txt|z|'

echo "═══ time 时间 ═══"
t "now_ms/hms" '> io
> time

= main() int
  ! io.println(time.now_ms() > 0)
  ! io.println(time.hms(3725000))
  ^ 0
' 'true|01:02:05|'

t "Timer" '> io
> time

= main() int
  @ t *time.Timer = time.timer()
  ! time.start(t)
  ! io.println(time.stop(t) >= 0)
  ^ 0
' 'true|'

echo "═══ rand 随机（要先生成器）═══"
t "new/next/below" '> io
> rand

= main() int
  @ r *rand.Rng = rand.new(42)
  @ v int = rand.below(r, 100)
  ! io.println(v >= 0)
  ! io.println(v < 100)
  ^ 0
' 'true|true|'

echo "═══ env 环境变量（无默认值参数）═══"
t "get/has" '> io
> env
> str

= main() int
  ! io.println(env.get("__NO_SUCH__").len)
  ! io.println(env.has("__NO_SUCH__"))
  ^ 0
' '0|false|'

echo "═══ os 系统 ═══"
t "exists" '> io
> os

= main() int
  ! io.println(os.exists("/system"))
  ! io.println(os.exists("/no/such/path"))
  ^ 0
' 'true|false|'

echo "═══ test 断言 ═══"
t "eq_int/eq_str/passed" '> io
> test

= main() int
  ! test.eq_int(1 + 1, 2, "加法")
  ! test.eq_str("a", "a", "字符串")
  ! io.println(test.passed())
  ^ 0
' '2|'

echo "═══ json ═══"
t "jobj/set/find/jnum 往返" '> io
> json

= main() int
  @ o *json.J = json.jobj()
  ! json.set(o, "k", json.jnum(42))
  ! io.println(json.find(o, "k").num)
  ! io.println(json.has(o, "k"))
  ^ 0
' '42|true|'

t "jarr 数组" '> io
> json

= main() int
  @ a *json.J = json.jarr()
  ! json.push(a, json.jnum(7))
  ! json.push(a, json.jnum(8))
  ! io.println(json.nkids(a))
  ! io.println(json.at(a, 1).num)
  ^ 0
' '2|8|'

echo "═══ list 补充 ═══"
t "to_str/clear/from_ints" '> io
> list

= main() int
  @ l *list.List = list.new(4)
  ! list.push(l, 3)
  ! list.push(l, 4)
  ! io.println(list.to_str(l).len > 0)
  ! list.clear(l)
  ! io.println(list.len(l))
  ^ 0
' 'true|0|'

echo "═══ args 命令行 ═══"
t "count" '> io
> args

= main() int
  ! io.println(args.count() >= 0)
  ^ 0
' 'true|'

echo "═══ str 补充 ═══"
t "starts/index/repeat/hex/pad" '> io
> str

= main() int
  ! io.println(str.starts("hello", "he"))
  ! io.println(str.index("hello", "ll"))
  ! io.println(str.repeat("ab", 3))
  ! io.println(str.hex(255))
  ^ 0
' 'true|2|ababab|0xff|'

echo "═══ 综合：结构体 + list + utf8 ═══"
t "中文分词统计" '> io
> utf8
> list
> str

= main() int
  @ ws *list.List = utf8.words("你好 世界 翎")
  ! io.println(list.len(ws))
  ! io.println(utf8.word_at(ws, 0))
  ! io.println(utf8.word_at(ws, 2))
  ^ 0
' '3|你好|翎|'

echo ""
echo "───────────────────────────"
echo "通过 $pass  失败 $fail"
