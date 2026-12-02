#!/usr/bin/env python3
"""翎 · 网页版迷你 IDE 的后端。

浏览器里写代码，点「运行」→ 这里把它编译成机器码并执行 → 结果回给浏览器。
整个链路就是 lingc 干的事：没有解释器、没有虚拟机，跑的就是真机器码。

防死循环：编译和运行都套了 RLIMIT_CPU（内核强制），
所以就算写了个 `~ 1 > 0` 也只会被杀掉，不会把手机卡住。
"""
import http.server
import json
import os
import resource
import socketserver
import subprocess
import sys
import tempfile
import time
import urllib.parse

PORT = int(os.environ.get("LING_IDE_PORT", "8788"))
HERE = os.path.dirname(os.path.abspath(__file__))


def _first_dir(*cands):
    for c in cands:
        if c and os.path.isdir(c):
            return c
    return cands[-1]


# 位置链：环境变量 → IDE 旁边的仓库 → 工作区。装到哪台机器都不用改代码。
LING_ROOT = _first_dir(
    os.environ.get("LING_ROOT"),
    os.path.join(os.path.dirname(HERE), "ling"),
    "/storage/emulated/0/ling/ling",
)
SAVE_DIR = _first_dir(
    os.environ.get("LING_IDE_DIR"),
    "/storage/emulated/0/ling/我的程序",
    os.path.join(os.path.dirname(HERE), "我的程序"),
)
WORK = os.path.join(tempfile.gettempdir(), "ling-ide")

CPU_LIMIT = 5          # 秒：编译或运行超过这个 CPU 时间就由内核杀掉

_LINGC = {"path": None, "checked": False, "ver": ""}


def _try_lingc(c):
    """不只看执行位（共享存储的 -x 会骗人）：真跑一次 --version 才算数。"""
    if not c or not os.path.exists(c):
        return False
    try:
        p = subprocess.run([c, "--version"], capture_output=True, text=True, timeout=10)
        if p.returncode == 0:
            s = (p.stdout or p.stderr).strip()
            _LINGC["ver"] = s.splitlines()[0] if s else "lingc"
            return True
    except Exception:
        pass
    return False


def lingc_path():
    if _LINGC["checked"]:
        return _LINGC["path"]
    found = None
    for c in (os.environ.get("LINGC"),
              os.path.join(HERE, "lingc"),                      # 发行形态：lingc 与 ide.py 同目录
              os.path.join(LING_ROOT, "build", "lingc"),
              os.path.join(LING_ROOT, "bin", "lingc"),
              "/usr/local/bin/lingc"):
        if not c or not os.path.exists(c):
            continue
        if _try_lingc(c):
            _LINGC["path"] = c
            break
        if not found:
            found = c                                           # 在，但跑不动（多半是共享存储没执行位）
    if not _LINGC["path"] and found:
        # 手机共享存储挂着 noexec：把编译器拷到可执行的临时目录再跑，装到哪都能用
        os.makedirs(WORK, exist_ok=True)
        dst = os.path.join(WORK, "lingc")
        try:
            open(dst, "wb").write(open(found, "rb").read())
            os.chmod(dst, 0o755)
            if _try_lingc(dst):
                _LINGC["path"] = dst
        except Exception:
            pass
    _LINGC["checked"] = True
    return _LINGC["path"]


def limit():
    """子进程的 CPU 时间上限（内核执行，PRoot 里也拦得住）。"""
    try:
        resource.setrlimit(resource.RLIMIT_CPU, (CPU_LIMIT, CPU_LIMIT + 2))
    except Exception:
        pass


def run_cmd(args, timeout=20, stdin_text=None, env=None):
    t0 = time.time()
    try:
        p = subprocess.run(args, capture_output=True, text=True, timeout=timeout,
                           input=stdin_text, env=env, preexec_fn=limit)
        return p.returncode, p.stdout, p.stderr, int((time.time() - t0) * 1000)
    except subprocess.TimeoutExpired:
        return -9, "", "运行超时（超过 %d 秒）—— 程序里可能有停不下来的循环" % CPU_LIMIT, int((time.time() - t0) * 1000)
    except OSError as e:
        return -1, "", "启动失败：%s" % e, int((time.time() - t0) * 1000)

def do_run(code, stdin_text=None):
    os.makedirs(WORK, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="run-", dir=WORK) as job:
        return _do_run(code, stdin_text, job)


def _do_run(code, stdin_text, job):
    src = os.path.join(job, "main.ling")
    exe = os.path.join(job, "main")
    with open(src, "w", encoding="utf-8") as f:
        f.write(code)


    lg = lingc_path()
    if not lg:
        return {"ok": False, "stage": "找不到编译器", "out": "", "err": "lingc 不在预期位置"}
    if os.path.exists(exe):
        os.unlink(exe)

    rc, out, err, cms = run_cmd([lg, "-t", "android", "-o", exe, src], timeout=30,
                                env={**os.environ, "LING_HOME": os.path.join(LING_ROOT, "rt")})
    if rc != 0 or not os.path.exists(exe):
        msg = (err or out).strip()
        return {"ok": False, "stage": "编译", "out": out, "err": msg or "编译失败",
                "cms": cms, "ver": _LINGC["ver"]}

    size = os.path.getsize(exe)
    os.chmod(exe, 0o755)
    rc, out2, err, rms = run_cmd([exe], timeout=CPU_LIMIT + 10, stdin_text=stdin_text or "")
    body = out2 + err
    base = {"stage": "运行", "out": body, "code": rc, "cms": cms, "rms": rms,
            "size": size, "ver": _LINGC["ver"], "err": ""}
    if rc == 0:
        base["ok"] = True
        return base
    base["ok"] = False
    if rc < 0:
        sig = -rc
        why = {24: "程序跑了超过 %d 秒被系统杀掉 —— 多半是循环停不下来（~ 条件 一直是真）"
                   % CPU_LIMIT,
               9: "程序被强制结束（可能是内存超了）",
               11: "程序段错误（内存访问越界）"}
        base["err"] = why.get(sig, "程序异常结束（信号 %d）" % sig)
    else:
        base["err"] = "程序正常结束，退出码 %d" % rc
    return base


def do_save(name, code):
    if not name:
        return {"ok": False, "err": "先填个文件名"}
    name = "".join(ch for ch in name if ch not in "/\\:*?\"<>|").strip()
    if not name or name in (".", "..") or any(ord(ch) < 32 for ch in name):
        return {"ok": False, "err": "文件名为空或含控制字符"}
    if not name.endswith(".ling"):
        name += ".ling"
    tmp = None
    try:
        os.makedirs(SAVE_DIR, exist_ok=True)
        path = os.path.join(SAVE_DIR, name)
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=SAVE_DIR,
                                         prefix=".save-", delete=False) as f:
            tmp = f.name
            f.write(code)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
        return {"ok": True, "path": path}
    except OSError as e:
        return {"ok": False, "err": "保存失败：%s" % e}
    finally:
        if tmp and os.path.exists(tmp):
            os.unlink(tmp)


def _safe_open_dirs():
    ds = [SAVE_DIR, os.path.join(os.path.dirname(HERE), "上手"),
          os.path.join(LING_ROOT, "上手"), os.path.join(LING_ROOT, "examples")]
    return [os.path.realpath(d) for d in ds if os.path.isdir(d)]


def do_list():
    out = []
    for d in _safe_open_dirs():
        for n in sorted(os.listdir(d)):
            if n.endswith(".ling"):
                out.append({"dir": d, "name": n})
    return {"ok": True, "files": out, "save_dir": SAVE_DIR}


def do_open(path):
    rp = os.path.realpath(path or "")
    if not any(rp == d or rp.startswith(d + os.sep) for d in _safe_open_dirs()):
        return {"ok": False, "err": "只能打开示例目录里的文件"}
    if not os.path.isfile(rp):
        return {"ok": False, "err": "找不到 " + path}
    return {"ok": True, "code": open(rp, encoding="utf-8").read()}


def do_version():
    lg = lingc_path()
    if not lg:
        return {"ok": False, "ver": "", "path": ""}
    return {"ok": True, "ver": _LINGC["ver"], "path": lg}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, obj, ctype="application/json; charset=utf-8", code=200):
        body = obj if isinstance(obj, bytes) else json.dumps(obj, ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        u = urllib.parse.urlparse(self.path)
        if u.path in ("/", "/index.html"):
            return self._send(PAGE.encode(), "text/html; charset=utf-8")
        if u.path == "/files":
            return self._send(do_list())
        if u.path == "/open":
            q = urllib.parse.parse_qs(u.query)
            return self._send(do_open(q.get("path", [""])[0]))
        if u.path == "/version":
            return self._send(do_version())
        return self._send({"ok": False, "err": "没有这个地址"}, code=404)

    def do_POST(self):
        self.connection.settimeout(15)
        try:
            n = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            return self._send({"ok": False, "err": "请求长度格式错误"}, code=400)
        if n < 0 or n > 2 * 1024 * 1024:
            return self._send({"ok": False, "err": "请求大小须在 0 至 2 MiB 内"}, code=413)
        try:
            data = json.loads(self.rfile.read(n) or b"{}")
        except (ValueError, UnicodeError, OSError):
            return self._send({"ok": False, "err": "请求 JSON 无效或读取超时"}, code=400)
        if not isinstance(data, dict) or any(
                not isinstance(data.get(k, ""), str) for k in ("code", "stdin", "name")):
            return self._send({"ok": False, "err": "请求须为对象，代码、输入和名称须为文本"}, code=400)
        if self.path == "/run":
            return self._send(do_run(data.get("code", ""), data.get("stdin", "")))
        if self.path == "/save":
            return self._send(do_save(data.get("name", ""), data.get("code", "")))
        return self._send({"ok": False, "err": "没有这个地址"}, code=404)


PAGE = r"""<!DOCTYPE html>
<html lang="zh-CN"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#12151c">
<title>翎 · 写代码</title>
<style>
  :root { --bg:#0f1218; --panel:#171c26; --panel2:#1d2330; --line:#2a3242; --line2:#39435a;
          --fg:#d8e0ee; --dim:#7d8aa3; --acc:#5ec8a0; --acc2:#4a8fe7;
          --err:#ff7b72; --warn:#e3b341; --num:#79c0ff; --kw:#d2a8ff; --st:#e3b341; }
  * { box-sizing:border-box; -webkit-tap-highlight-color:transparent; }
  html,body { height:100%; }
  body { margin:0; background:var(--bg); color:var(--fg); display:flex; flex-direction:column;
         font:15px/1.5 -apple-system,"PingFang SC","Noto Sans SC",system-ui,sans-serif; }
  header { padding:8px 10px; border-bottom:1px solid var(--line); display:flex; gap:8px;
           align-items:center; flex-wrap:wrap; background:var(--panel); }
  h1 { font-size:16px; margin:0 6px 0 0; font-weight:700; letter-spacing:.5px; }
  h1 span { color:var(--acc); }
  #ver { font-size:11px; color:var(--dim); border:1px solid var(--line); border-radius:999px;
         padding:1px 8px; margin-right:auto; white-space:nowrap; overflow:hidden; text-overflow:ellipsis; max-width:34vw; }
  button { background:var(--panel2); color:var(--fg); border:1px solid var(--line);
           border-radius:9px; padding:9px 13px; font-size:14px; }
  button:active { background:#232a38; }
  button.go { background:var(--acc); color:#08150f; border-color:var(--acc); font-weight:800;
              padding:9px 18px; font-size:15px; box-shadow:0 2px 10px rgba(94,200,160,.25); }
  button.go:disabled { opacity:.55; }
  select,input { background:var(--panel2); color:var(--fg); border:1px solid var(--line);
                 border-radius:9px; padding:8px; font-size:14px; max-width:42vw; }
  #name { width:9.5em; max-width:38vw; }

  #split { display:flex; flex:1; min-height:0; flex-direction:column; }
  #edwrap { flex:1.25; min-height:0; display:flex; margin:8px; border:1px solid var(--line);
            border-radius:12px; overflow:hidden; background:#0d1017; }
  #outwrap { flex:1; min-height:0; display:flex; flex-direction:column; margin:0 8px 8px;
             border:1px solid var(--line); border-radius:12px; overflow:hidden; background:#0d1017; }
  body[data-split="code"] #outwrap { display:none; }
  body[data-split="out"]  #edwrap  { display:none; }
  body[data-split="code"] #edwrap { flex:1; margin-bottom:8px; }

  #gut { background:#0d1017; color:#45516b; font:500 14px/1.6 ui-monospace,Menlo,Consolas,"Courier New",monospace;
         padding:12px 6px 12px 10px; text-align:right; min-width:3.2em; overflow:hidden;
         border-right:1px solid var(--line); user-select:none; }
  #edbox { position:relative; flex:1; overflow:hidden; }
  #hl,#code { position:absolute; inset:0; margin:0; border:0; padding:12px;
              font:500 14px/1.6 ui-monospace,Menlo,Consolas,"Courier New",monospace;
              white-space:pre; overflow-wrap:normal; tab-size:2; letter-spacing:0; }
  #hl { pointer-events:none; color:var(--fg); overflow:hidden; }
  #code { background:transparent; color:transparent; caret-color:var(--fg);
          resize:none; outline:none; overflow:auto; -webkit-text-fill-color:transparent; }
  #code::selection { background:rgba(94,200,160,.25); }
  .mk { color:var(--acc); font-weight:800; }
  .cm { color:#5b6a86; font-style:italic; }
  .st { color:var(--st); }
  .nu { color:var(--num); }
  .kw { color:var(--kw); }
  .md { color:var(--acc2); font-weight:600; }

  #tabs { display:flex; gap:6px; padding:8px 8px 0; align-items:center; }
  .tab { border:1px solid var(--line); background:transparent; color:var(--dim);
         border-radius:999px; padding:4px 12px; font-size:13px; }
  .tab.on { background:var(--panel2); color:var(--fg); border-color:var(--line2); }
  #meta { margin-left:auto; font-size:11.5px; color:var(--dim); display:flex; gap:6px; flex-wrap:wrap; }
  #meta b { color:var(--acc); font-weight:600; }
  #out,#pv { margin:8px; padding:10px 12px; overflow:auto; flex:1; min-height:0;
             font:13.5px/1.55 ui-monospace,Menlo,Consolas,monospace; white-space:pre-wrap; word-break:break-all; }
  #pv { display:flex; flex-wrap:wrap; gap:14px; align-content:flex-start; }
  .tag { display:inline-block; font-size:12px; padding:2px 10px; border-radius:999px; margin-bottom:8px; }
  .ok { background:#12352a; color:var(--acc); }
  .bad { background:#3a1d1d; color:var(--err); }
  .lk { color:var(--warn); text-decoration:underline; cursor:pointer; }
  .hint { color:var(--dim); font-size:12px; padding:0 12px 10px; }
  .hint code { color:var(--warn); }
  details.src { margin:0 8px; }
  details.src summary { cursor:pointer; color:var(--dim); font-size:12.5px; padding:6px 2px; }
  #stdin { width:100%; height:4.2em; background:#0d1017; color:var(--fg); border:1px solid var(--line);
           border-radius:9px; padding:8px; font:13px/1.5 ui-monospace,monospace; resize:vertical; }

  /* ── 界面预览（渲染 @@LING: 协议）── */
  .win { width:290px; max-width:100%; border:1px solid var(--line2); border-radius:16px; overflow:hidden;
         background:var(--panel); box-shadow:0 6px 22px rgba(0,0,0,.35); transition:opacity .3s; }
  .win.closed { opacity:.5; }
  .win .bar { padding:9px 12px; font-size:13px; font-weight:700; display:flex; justify-content:space-between;
              background:var(--panel2); border-bottom:1px solid var(--line); }
  .win .bar em { font-style:normal; color:var(--dim); font-weight:400; font-size:11px; }
  .win .bd { min-height:130px; padding:10px; display:flex; flex-direction:column; gap:6px;
             background:#12151c; color:#d8e0ee; transition:background .25s; }
  .win .st2 { padding:6px 12px; font-size:12px; border-top:1px solid var(--line); color:var(--dim);
              background:var(--panel2); min-height:1.6em; }
  .lcard { border:1.5px solid var(--thac,#5ec8a0); border-radius:11px; padding:8px 10px; }
  .lcard b { display:block; font-size:13px; margin-bottom:3px; }
  .lrow { display:flex; flex-direction:row; gap:6px; align-items:stretch; }
  .lcol { display:flex; flex-direction:column; gap:6px; }
  .ltxt { font-size:13.5px; line-height:1.5; }
  .lhint { font-size:12px; opacity:.65; }
  .lbtn { display:inline-block; border:1px solid var(--thac,#5ec8a0); color:var(--thac,#5ec8a0);
          border-radius:999px; padding:4px 14px; font-size:12.5px; width:max-content; }
  .lin { border:1px solid var(--line2); border-radius:8px; padding:7px 10px; font-size:12.5px;
         opacity:.75; background:rgba(127,127,127,.08); }
  .lsp { flex:none; }
  .rbadge { font-size:11px; color:var(--thac,#5ec8a0); border:1px dashed var(--thac,#5ec8a0);
            border-radius:999px; padding:1px 9px; width:max-content; margin-bottom:2px; }

  #toast { position:fixed; left:50%; bottom:24px; transform:translateX(-50%);
           background:var(--panel2); border:1px solid var(--line2); color:var(--fg); border-radius:10px;
           padding:9px 16px; font-size:13.5px; opacity:0; pointer-events:none; transition:opacity .25s;
           max-width:86vw; box-shadow:0 6px 20px rgba(0,0,0,.4); z-index:9; }
  #toast.on { opacity:1; }
  @media (min-width:760px){ .win { width:320px; } }
</style></head>
<body data-split="both">
<header>
  <h1>翎 <span>·</span> 写代码</h1>
  <span id="ver">…</span>
  <button class="go" id="run">运行 ▸</button>
  <button id="split" title="切换分栏">⬍</button>
  <select id="samples"><option value="">示例…</option></select>
  <input id="name" placeholder="文件名" value="">
  <button id="save">保存</button>
  <button id="clear">清空</button>
</header>
<div id="split">
  <div id="edwrap">
    <div id="gut"><div id="gutin">1</div></div>
    <div id="edbox">
      <pre id="hl" aria-hidden="true"></pre><textarea id="code" spellcheck="false" autocomplete="off" wrap="off"></textarea>
    </div>
  </div>
  <div id="outwrap">
    <div id="tabs">
      <button class="tab on" id="tab-out">输出</button>
      <button class="tab" id="tab-pv">界面预览</button>
      <span id="meta"></span>
    </div>
    <details class="src" id="stdinbox"><summary>程序输入（stdin）—— 猜数字、io.ask 用</summary>
      <textarea id="stdin" placeholder="程序 read_line 读到的每一行，按顺序写这里"></textarea>
    </details>
    <pre id="out">点「运行 ▸」看结果。（电脑上 Ctrl/⌘ + Enter）</pre>
    <div id="pv" hidden></div>
  </div>
</div>
<div class="hint" id="hint">
  每行以标记开头：<code>&gt;</code> 引入 · <code>=</code> 函数 · <code>@</code> 声明 ·
  <code>$</code> 赋值 · <code>!</code> 调用 · <code>^</code> 返回 ·
  <code>?</code> 条件 · <code>\</code> 否则 · <code>~</code> 循环 · <code>*</code> 遍历
</div>
<div id="toast"></div>
<script>
const $ = id => document.getElementById(id);
const codeEl = $('code'), hlEl = $('hl'), gutEl = $('gutin');

const STARTER = `> io

= main() int
  @ 苹果 int = 12
  @ 梨 int = 30
  ! io.println(苹果 + 梨)
  ^ 0
`;

const UI_DEMO = `> ui
> str

# 界面 = 状态的函数：同一画法，喂不同状态，画出来不一样
= 画(w int, 计数 int)
  ! ui.行(w)
  ! ui.卡片(w, "计数器")
  ! ui.文本(w, "当前：" + str.num(计数))
  ? 计数 > 0
    ! ui.状态(w, "有内容")
  \\
    ! ui.状态(w, "空")
  ! ui.布局结束(w)

= main() int
  @ w int = ui.app("状态重绘")
  ! ui.极简(w)
  ! ui.重绘(w, 0, 画)
  ! ui.重绘(w, 1, 画)
  ! ui.重绘(w, 2, 画)
  ! ui.关闭(w)
  ^ 0
`;

const BUILTINS = [
  { name: "界面演示（ui.重绘）", code: UI_DEMO },
];

/* ── 高亮 + 行号 ─────────────────────────────────────── */
const esc = s => s.replace(/[&<>]/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;'}[c]));
const KW = new Set(("fn var let const if elif else while for in return break continue defer import type struct pub cast assert slice true false null and or not " +
  "函数 设 可变 常量 如果 另若 否则 当 循 于 步 返回 打断 继续 缓行 遍历 类型 结构 引入 真 假 空 与 或 非 的").split(" "));
const MOD = new Set("io str ui gui dyn event map list json fs mem time math utf8 sort bytes path rand env args os fmt test input_event 手机".split(" "));
const TOK = /(#[^\n]*)|(「[^」]*」|"(?:[^"\\]|\\.)*")|(\b\d+(?:\.\d+)?\b)|([A-Za-z_\u4e00-\u9fff][A-Za-z0-9_\u4e00-\u9fff]*)|([\s\S])/g;

function hlLine(line) {
  let out = "", rest = line;
  const m = rest.match(/^(\s*)([>:$@!^?\\~*])(?=\s|$)/);
  if (m) { out = esc(m[1]) + '<span class="mk">' + esc(m[2]) + '</span>'; rest = rest.slice(m[0].length); }
  let t; TOK.lastIndex = 0;
  while ((t = TOK.exec(rest))) {
    if (t[1]) out += '<span class="cm">' + esc(t[1]) + '</span>';
    else if (t[2]) out += '<span class="st">' + esc(t[2]) + '</span>';
    else if (t[3]) out += '<span class="nu">' + esc(t[3]) + '</span>';
    else if (t[4]) {
      const w = t[4], after = rest[TOK.lastIndex];
      if (KW.has(w)) out += '<span class="kw">' + esc(w) + '</span>';
      else if (MOD.has(w) && after === '.') out += '<span class="md">' + esc(w) + '</span>';
      else out += esc(w);
    } else out += esc(t[5]);
  }
  return out;
}
function refresh() {
  const v = codeEl.value;
  hlEl.innerHTML = v.split('\n').map(hlLine).join('\n');
  const n = v.split('\n').length;
  let g = ''; for (let i = 1; i <= n; i++) g += i + '\n';
  gutEl.textContent = g;
  syncScroll();
  localStorage.setItem('ling.code', v);
}
function syncScroll() {
  hlEl.style.transform = 'translate(' + (-codeEl.scrollLeft) + 'px,' + (-codeEl.scrollTop) + 'px)';
  gutEl.style.transform = 'translateY(' + (-codeEl.scrollTop) + 'px)';
}
codeEl.addEventListener('input', refresh);
codeEl.addEventListener('scroll', syncScroll);

codeEl.addEventListener('keydown', e => {
  if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') { e.preventDefault(); run(); return; }
  if (e.key === 'Tab') {
    e.preventDefault();
    document.execCommand('insertText', false, '  ') ||
      codeEl.setRangeText('  ', codeEl.selectionStart, codeEl.selectionEnd, 'end');
    refresh();
  }
  if (e.key === 'Enter') {
    e.preventDefault();
    const v = codeEl.value, s = codeEl.selectionStart;
    const ls = v.lastIndexOf('\n', s - 1) + 1;
    const cur = v.slice(ls, s);
    const ind = (cur.match(/^\s*/) || [''])[0];
    const opens = /^[?~*=:\\]/.test(cur.trim());
    const ins = '\n' + ind + (opens ? '  ' : '');
    document.execCommand('insertText', false, ins) ||
      codeEl.setRangeText(ins, s, codeEl.selectionEnd, 'end');
    refresh();
  }
});

/* ── 输出 & 界面预览 ─────────────────────────────────── */
const ERR_RE = /((?:main\.ling|翎):(\d+)(?::(\d+))?)/g;
function linkify(t) {
  return t.replace(/[&<>]/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;'}[c]))
          .replace(ERR_RE, (m, _a, l, c) =>
            '<a class="lk" data-l="' + l + '" data-c="' + (c || 1) + '">' + m + '</a>');
}
$('out').addEventListener('click', e => {
  const a = e.target.closest('.lk'); if (!a) return;
  const line = +a.dataset.l, col = +a.dataset.c;
  const lines = codeEl.value.split('\n');
  let pos = 0; for (let i = 0; i < line - 1 && i < lines.length; i++) pos += lines[i].length + 1;
  pos += Math.max(0, col - 1);
  codeEl.focus(); codeEl.setSelectionRange(pos, pos + (lines[line-1] ? lines[line-1].length : 0));
  const lh = 14 * 1.6;
  codeEl.scrollTop = Math.max(0, (line - 4) * lh);
  syncScroll();
});

function toast(msg) {
  const t = $('toast'); t.textContent = msg; t.classList.add('on');
  clearTimeout(t._h); t._h = setTimeout(() => t.classList.remove('on'), 2200);
}
function meta(chips) { $('meta').innerHTML = chips; }
function tab(which) {
  const pv = which === 'pv';
  $('tab-out').classList.toggle('on', !pv);
  $('tab-pv').classList.toggle('on', pv);
  $('out').hidden = pv; $('pv').hidden = !pv;
}
$('tab-out').onclick = () => tab('out');
$('tab-pv').onclick = () => tab('pv');

/* 把 @@LING: 协议画成窗口 */
function renderPreview(text) {
  const root = $('pv'); root.innerHTML = '';
  const wins = new Map(), stacks = new Map();
  const THEMES = { '极简': {bg:'#12151c', fg:'#d8e0ee', ac:'#5ec8a0'},
                   '默认': {bg:'#f6f8fb', fg:'#1c2733', ac:'#4a8fe7'} };
  const el = (cls, txt) => { const d = document.createElement('div'); d.className = cls;
    if (txt != null) d.textContent = txt; return d; };
  const bd = w => { const s = stacks.get(w); return s.length ? s[s.length-1] : wins.get(w)._bd; };
  for (const line of text.split('\n')) {
    if (!line.startsWith('@@LING:') || !line.endsWith('@@')) continue;
    const p = line.slice(7, -2).split(':');
    const ty = p[0], w = p[1], rest = p.slice(2).join(':');
    if (ty === '界面' && !wins.has(w)) {
      const f = el('win'); f._bd = el('bd'); f._st = el('st2');
      const bar = el('bar'); const t = el('span', rest || '窗口'); const em = el('em', 'win ' + w);
      bar.append(t, em); f.append(bar, f._bd, f._st); root.append(f);
      wins.set(w, f); stacks.set(w, []);
    } else if (!wins.has(w)) continue;
    const f = wins.get(w);
    if (ty === '主题') {
      let th = THEMES[rest];
      if (!th && rest.startsWith('自定义:')) { const c = rest.slice(4).split(':');
        th = {ac:'#'+(c[0]||'888888'), bg:'#'+(c[1]||'12151c'), fg:'#'+(c[2]||'d8e0ee')}; }
      if (th) { f._bd.style.background = th.bg; f._bd.style.color = th.fg;
        f._bd.style.setProperty('--thac', th.ac); f.style.setProperty('--thac', th.ac); }
    } else if (ty === '重绘' || ty === '刷新') {
      f._bd.innerHTML = ''; stacks.set(w, []); f._bd.append(el('rbadge', ty === '重绘' ? '重绘 v' + rest : '刷新'));
    } else if (ty === '布局开始') { const d = el(rest === '行' ? 'lrow' : 'lcol'); bd(w).append(d); stacks.get(w).push(d);
    } else if (ty === '布局结束') { const s = stacks.get(w); if (s.length) s.pop();
    } else if (ty === '卡片') { const d = el('lcard'); d.append(el('b', rest)); bd(w).append(d);
    } else if (ty === '文本') { bd(w).append(el('ltxt', rest));
    } else if (ty === '提示') { bd(w).append(el('lhint', rest));
    } else if (ty === '状态') { f._st.textContent = rest;
    } else if (ty === '间距') { const d = el('lsp'); d.style.height = (parseInt(rest)||0) + 'px'; bd(w).append(d);
    } else if (ty === '按钮') { bd(w).append(el('lbtn', rest));
    } else if (ty === '输入') { const d = el('lin', rest + ' ▏'); bd(w).append(d);
    } else if (ty === '关闭界面') { f.classList.add('closed'); f._st.textContent = '已关闭'; }
  }
  return wins.size > 0;
}

/* ── 运行 ───────────────────────────────────────────── */
async function run() {
  $('run').disabled = true;
  tab('out');
  $('out').innerHTML = '<div class="tag" style="background:var(--panel2);color:var(--dim)">编译中…</div>';
  meta('');
  try {
    const r = await fetch('/run', { method: 'POST',
      body: JSON.stringify({ code: codeEl.value, stdin: $('stdin').value }) });
    const d = await r.json();
    const ms = [];
    if (d.ver) ms.push('<b>' + esc(d.ver) + '</b>');
    if (d.cms != null) ms.push('编译 ' + d.cms + ' ms');
    if (d.rms != null) ms.push('运行 ' + d.rms + ' ms');
    if (d.size) ms.push('产物 ' + (d.size/1024).toFixed(1) + ' KB');
    if (d.code != null) ms.push('退出码 ' + d.code);
    meta(ms.join(' · '));
    if (d.ok) {
      $('out').innerHTML = '<div class="tag ok">成功</div>' + linkify(d.out || '（程序没有任何输出）');
      const hasUI = renderPreview(d.out || '');
      if (hasUI) tab('pv');
    } else {
      renderPreview(d.out || '');
      $('out').innerHTML = '<div class="tag bad">' + esc(d.stage || '出错') + '</div>'
        + linkify((d.err || '失败') + (d.out ? '\n\n' + d.out : ''));
    }
  } catch (e) { $('out').textContent = '连不上编译器：' + e; }
  $('run').disabled = false;
}
$('run').onclick = run;

/* ── 分栏 / 清空 / 保存 / 示例 ───────────────────────── */
const SPLITS = ['both', 'code', 'out'], SPLITLBL = {both:'⬍', code:'▲ 代码', out:'▼ 输出'};
let sp = 0;
$('split').onclick = () => { sp = (sp + 1) % 3;
  document.body.dataset.split = SPLITS[sp]; $('split').textContent = SPLITLBL[SPLITS[sp]];
  if (SPLITS[sp] !== 'out') setTimeout(refresh, 50); };
$('clear').onclick = () => { codeEl.value = ''; localStorage.setItem('ling.code',''); refresh(); toast('已清空'); };
$('save').onclick = async () => {
  const r = await fetch('/save', { method: 'POST',
    body: JSON.stringify({ name: $('name').value, code: codeEl.value }) });
  const d = await r.json();
  if (d.ok) { toast('已保存到 我的程序/' + d.path.split('/').pop()); loadFiles(); }
  else toast(d.err || '保存失败');
};
$('name').addEventListener('input', () => localStorage.setItem('ling.name', $('name').value));

async function loadFiles() {
  const sel = $('samples');
  while (sel.options.length > 1) sel.remove(1);
  const groups = {};
  try {
    const r = await fetch('/files'); const d = await r.json();
    for (const f of d.files || []) {
      const key = f.dir.endsWith('我的程序') ? '我的程序' : f.dir.endsWith('上手') ? '上手示例' : '英文示例';
      (groups[key] = groups[key] || []).push(f);
    }
  } catch (e) {}
  for (const [gname, files] of Object.entries(groups)) {
    const og = document.createElement('optgroup'); og.label = gname;
    for (const f of files) {
      const o = document.createElement('option');
      o.textContent = f.name; o.value = f.dir + '/' + f.name;
      og.appendChild(o);
    }
    sel.appendChild(og);
  }
  const og = document.createElement('optgroup'); og.label = '内置';
  for (const b of BUILTINS) { const o = document.createElement('option');
    o.textContent = b.name; o.value = b.code; og.appendChild(o); }
  sel.appendChild(og);
}
$('samples').onchange = async e => {
  if (!e.target.value) return;
  const og = e.target.selectedOptions[0].closest('optgroup');
  if (og && og.label === '内置') { codeEl.value = e.target.value; refresh(); e.target.value = ''; return; }
  const r = await fetch('/open?path=' + encodeURIComponent(e.target.value));
  const d = await r.json();
  if (d.ok) { codeEl.value = d.code; refresh(); $('name').value = e.target.value.split('/').pop(); toast('已打开 ' + e.target.value.split('/').pop()); }
  else toast(d.err || '打开失败');
  e.target.value = '';
};

/* ── 启动 ───────────────────────────────────────────── */
codeEl.value = localStorage.getItem('ling.code') || STARTER;
$('name').value = localStorage.getItem('ling.name') || '我的程序';
refresh(); loadFiles();
(async () => { try { const d = await (await fetch('/version')).json();
  $('ver').textContent = d.ver ? d.ver + ' · 直出 AArch64 机器码' : '找不到 lingc'; } catch(e){} })();
</script>
</body></html>
"""


def main():
    os.makedirs(WORK, exist_ok=True)
    lg = lingc_path()
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("127.0.0.1", PORT), Handler) as srv:
        print("翎 IDE 已启动：http://127.0.0.1:%d" % PORT)
        print("编译器：%s（%s）" % (lg or "（找不到！）", _LINGC["ver"]))
        print("运行时：%s" % LING_ROOT)
        print("保存到：%s" % SAVE_DIR)
        sys.stdout.flush()
        srv.serve_forever()


if __name__ == "__main__":
    main()