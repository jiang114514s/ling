#!/usr/bin/env python3
"""push_gitcode.py — 在没有 git 的机器上，把一个目录树作为**单个提交**推到 GitCode。

为什么手写：这台机器没有 git（也没有 curl），而 GitCode 的 REST API 只有
「一个文件一个提交」的 contents 接口，216 个文件会变成 216 个提交。所以直接说
git 协议：构造 blob/tree/commit 三个对象 + 一个全量 pack，POST 到
`/git-receive-pack`。服务器回 report-status。

用法：
    python3 push_gitcode.py --repo https://gitcode.com/jiang114/ling.git \
        --user jiang114 --token <TOKEN> --src D:\\ling\\ling --branch main \
        --message "..." [--dry]

只实现 push 需要的最小集合：无 delta（全量对象）、object-format=sha1。
"""
import argparse
import base64
import hashlib
import os
import re
import struct
import sys
import time
import urllib.request
import zlib

EXCLUDE_DIRS = {".backup", "build", "out_win", "__pycache__", ".git", ".harness", "dist", "tmp"}


def walk(root):
    """收集 (相对路径 POSIX 形式, 绝对路径)。排除构建产物与会话备份。"""
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in EXCLUDE_DIRS)
        for fn in sorted(filenames):
            if fn.endswith(".exe"):
                continue
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            out.append((rel, full))
    return out


def blob_obj(data):
    full = b"blob %d\0" % len(data) + data
    # 同样：pack 里放裸 data，sha 按带头的完整对象算
    return hashlib.sha1(full).hexdigest(), data


def tree_obj(entries):
    """entries: [(name, mode_bytes, sha_hex)]"""
    # git 排序：目录按 name + '/' 比较
    entries = sorted(entries, key=lambda e: (e[0] + "/" if e[1] == b"40000" else e[0]).encode())
    body = b""
    for name, mode, sha in entries:
        body += mode + b" " + name.encode("utf-8") + b"\0" + bytes.fromhex(sha)
    full = b"tree %d\0" % len(body) + body
    return hashlib.sha1(full).hexdigest(), body


def build_tree(paths, blobs):
    """把扁平路径列表组织成嵌套树，返回根树 sha。"""
    root = {}
    for rel in paths:
        parts = rel.split("/")
        node = root
        for p in parts[:-1]:
            node = node.setdefault(p, {})
        node[parts[-1]] = blobs[rel]

    created = []

    def emit(node):
        entries = []
        for name, val in node.items():
            if isinstance(val, dict):
                sha = emit(val)
                entries.append((name, b"40000", sha))
            else:
                entries.append((name, b"100644", val))
        sha, body = tree_obj(entries)
        created.append((sha, body))
        return sha

    root_sha = emit(root)
    return root_sha, created


def commit_obj(tree_sha, parent, message, author, ts):
    tz = b"+0800"
    lines = [b"tree " + tree_sha.encode()]
    if parent:
        lines.append(b"parent " + parent.encode())
    ident = author.encode() + b" " + str(ts).encode() + b" " + tz
    lines.append(b"author " + ident)
    lines.append(b"committer " + ident)
    body = b"\n".join(lines) + b"\n\n" + message.encode("utf-8") + b"\n"
    full = b"commit %d\0" % len(body) + body
    # 注意：pack 里要放**裸内容**（不含 `commit <len>\0` 头），类型与长度在 pack
    # 对象头里写。把 full 塞进 pack 会让服务器算出另一个 sha，报
    # `error: bogus commit object …` / `fatal: invalid commit`。
    return hashlib.sha1(full).hexdigest(), body


def varint_header(typ, size):
    """pack 对象头：type 在 4..6 位，size 用 7 位一组，首字节带续位。"""
    b = bytearray()
    c = (typ << 4) | (size & 0x0F)
    size >>= 4
    while size:
        b.append(c | 0x80)
        c = size & 0x7F
        size >>= 7
    b.append(c)
    return bytes(b)


TYPE = {"commit": 1, "tree": 2, "blob": 3}


def make_pack(objs):
    """objs: [(type_name, body)]"""
    out = bytearray(b"PACK" + struct.pack(">II", 2, len(objs)))
    for tname, body in objs:
        out += varint_header(TYPE[tname], len(body))
        out += zlib.compress(body, 6)
    out += hashlib.sha1(bytes(out)).digest()
    return bytes(out)


def pkt(data):
    if isinstance(data, str):
        data = data.encode()
    return b"%04x" % (len(data) + 4) + data


class Auth(urllib.request.BaseHandler):
    def __init__(self, user, token):
        self.hdr = "Basic " + base64.b64encode(("%s:%s" % (user, token)).encode()).decode()

    def http_request(self, req):
        req.add_header("Authorization", self.hdr)
        return req

    # https 的钩子名是 https_request（不是 http_request）—— 只写前者会让
    # 认证头根本发不出去，服务器一律回 401，看起来像令牌失效。
    https_request = http_request


def opener(user, token):
    o = urllib.request.build_opener(Auth(user, token))
    o.addheaders = [("User-Agent", "ling-publisher/1.0")]
    return o


def parse_pkt_lines(raw):
    """把 pkt-line 流拆成载荷列表（长度前缀是 4 位十六进制，含前缀本身）。"""
    out = []
    i = 0
    while i + 4 <= len(raw):
        try:
            n = int(raw[i:i + 4], 16)
        except ValueError:
            break
        if n == 0:
            i += 4
            continue
        if n < 4 or i + n > len(raw):
            break
        out.append(raw[i + 4:i + n])
        i += n
    return out


def get_refs(repo, op):
    url = repo.rstrip("/") + "/info/refs?service=git-receive-pack"
    with op.open(url, timeout=60) as r:
        raw = r.read()
    refs = {}
    for payload in parse_pkt_lines(raw):
        # 广告行形如 `<sha> <ref>\0<capabilities>`：NUL 之前才是 ref
        line = payload.split(b"\0")[0].decode("utf-8", "replace").strip()
        if line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) >= 2 and len(parts[0]) == 40:
            refs[parts[1]] = parts[0]
    return refs


def push(repo, op, old, new, branch, pack, force=False):
    url = repo.rstrip("/") + "/git-receive-pack"
    caps = " report-status side-band-64k ofs-delta object-format=sha1"
    # 非快进（孤儿提交替换历史）时，ref 名前面要带 '+' —— 这是 git 协议的写法。
    ref = ("+refs/heads/%s" if force else "refs/heads/%s") % branch
    body = pkt("%s %s %s\0%s" % (old, new, ref, caps))
    body += b"0000"
    body += pack
    req = urllib.request.Request(url, data=body, method="POST")
    req.add_header("Content-Type", "application/x-git-receive-pack-request")
    req.add_header("Accept", "application/x-git-receive-pack-result")
    with op.open(req, timeout=300) as r:
        return r.read()


def parse_report(raw):
    """把 report 拆成文本，返回 (ok, 文本)。

    两种形状都要认：server 可能按我们请求的 side-band-64k 回（每段首字节是 1/2/3
    的通道号），也可能直接回裸 pkt-line（首字节就是 'u'/'n' 这种正文）。
    只认 side-band 会让"被拒"的推送看起来像成功 —— 这正是踩过的坑。
    """
    out = []
    i = 0
    while i + 4 <= len(raw):
        try:
            n = int(raw[i:i + 4], 16)
        except ValueError:
            break
        if n == 0:
            i += 4
            continue
        chunk = raw[i + 4:i + n]
        i += n
        if not chunk:
            continue
        if chunk[0] in (1, 2, 3):
            out.append(("ERR " if chunk[0] == 3 else "") + chunk[1:].decode("utf-8", "replace"))
        else:
            out.append(chunk.decode("utf-8", "replace"))
    text = "".join(out)
    # 判定只看 report-status 的结论行：`unpack ok` + 每个 ref 的 `ok <ref>` / `ng <ref> …`。
    # 不能用 `"ng " in text`：服务器会先打 "Start Git Hooks Checking [PASSED]"，里面含 "ng "。
    ok = "unpack ok" in text and not re.search(r"(?m)^ng\s", text)
    return ok, text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--user", required=True)
    ap.add_argument("--token", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--branch", default="main")
    ap.add_argument("--message", default="翎 (Ling) 首次发布")
    ap.add_argument("--author", default=None)
    ap.add_argument("--dry", action="store_true")
    ap.add_argument("--orphan", action="store_true", help="不带 parent：把历史压成单个提交")
    ap.add_argument("--force", action="store_true", help="允许非快进（配合 --orphan 清历史）")
    a = ap.parse_args()

    root = os.path.abspath(a.src)
    files = walk(root)
    print("收集 %d 个文件（已排除 .backup/build/out_win/__pycache__/*.exe）" % len(files))

    blobs = {}
    blob_objs = []
    total = 0
    for rel, full in files:
        data = open(full, "rb").read()
        total += len(data)
        sha, body = blob_obj(data)
        blobs[rel] = sha
        blob_objs.append((sha, body))
    print("blob %d 个，共 %.2f MB" % (len(blob_objs), total / 1048576))

    tree_sha, tree_objs = build_tree([rel for rel, _ in files], blobs)
    print("tree 对象 %d 个，根树 %s" % (len(tree_objs), tree_sha))

    op = opener(a.user, a.token)
    refs = get_refs(a.repo, op)
    old = refs.get("refs/heads/%s" % a.branch, "0" * 40)
    print("远端 refs/heads/%s = %s" % (a.branch, old))

    author = a.author or ("%s <%s@users.noreply.gitcode.com>" % (a.user, a.user))
    parent = None if (a.orphan or old == "0" * 40) else old
    csha, cbody = commit_obj(tree_sha, parent, a.message, author, int(time.time()))
    print("commit %s（parent=%s）" % (csha, parent or "无（孤儿提交）"))

    # 同一个对象在 pack 里只能出现一次：内容相同的文件会算出同一个 blob sha
    # （比如几个空文件、重复的 .txt/.md），不去重服务器直接报
    # `The same object … appears twice in the pack`。
    items = ([("commit", csha, cbody)]
             + [("tree", s, b) for s, b in tree_objs]
             + [("blob", s, b) for s, b in blob_objs])
    seen = set()
    objs = []
    for tname, sha, body in items:
        if (tname, sha) in seen:
            continue
        seen.add((tname, sha))
        objs.append((tname, body))
    pack = make_pack(objs)
    print("pack %.2f MB（%d 个对象，去重前 %d）" % (len(pack) / 1048576, len(objs), len(items)))

    if a.dry:
        print("--dry：不发")
        return 0

    raw = push(a.repo, op, old, csha, a.branch, pack, force=a.force)
    ok, text = parse_report(raw)
    print(text.strip()[:800])
    if not ok:
        print("PUSH=FAIL")
        return 1
    print("PUSH=PASS  %s/tree/%s" % (a.repo.rstrip('/').replace('.git', ''), a.branch))
    return 0


if __name__ == "__main__":
    sys.exit(main())
