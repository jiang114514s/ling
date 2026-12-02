#!/usr/bin/env python3
"""push_github_api.py — 用 GitHub 的 git data API 把一棵目录树推成**单个提交**。

为什么不用 git 协议：这台机器没有 git；手写的 git 智能 HTTP 推到 GitCode 是通的，
但到 github.com 的 `POST /git-receive-pack` 会被中间环节掐断（`Errno 10054`），
而 `api.github.com` 是通的。GitHub 恰好提供了完整的「对象级」接口：

    POST /git/blobs    {content(base64), encoding:"base64"}      -> blob sha
    POST /git/trees    {tree:[{path, mode:"100644", type:"blob", sha}]} -> tree sha
    POST /git/commits  {message, tree, parents:[]}                -> commit sha
    POST /git/refs     {ref:"refs/heads/main", sha}               -> 建分支

于是整棵树只需要 1 次 tree + 1 次 commit + 1 次 ref，加上每个文件一次 blob。

用法：
    python3 push_github_api.py --repo jiang114514s/ling --token <TOKEN> \
        --src /path/to/tree --branch main --message "..."
"""
import argparse
import base64
import hashlib
import json
import os
import sys
import time
import urllib.error
import urllib.request

EXCLUDE_DIRS = {".backup", "build", "out_win", "__pycache__", ".git", ".harness", "dist", "tmp"}
API = "https://api.github.com"


def walk(root):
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


class GH:
    def __init__(self, token):
        self.token = token
        self.calls = 0

    def call(self, method, path, body=None, retries=5):
        url = API + path if path.startswith("/") else path
        data = json.dumps(body).encode() if body is not None else None
        last = None
        for attempt in range(retries):
            req = urllib.request.Request(url, data=data, method=method)
            req.add_header("Authorization", "token " + self.token)
            req.add_header("Accept", "application/vnd.github+json")
            req.add_header("User-Agent", "ling-publisher")
            if data:
                req.add_header("Content-Type", "application/json")
            try:
                with urllib.request.urlopen(req, timeout=90) as r:
                    self.calls += 1
                    raw = r.read()
                    return json.loads(raw) if raw.strip() else {}
            except urllib.error.HTTPError as e:
                payload = e.read().decode("utf-8", "replace")[:400]
                last = "HTTP %d %s" % (e.code, payload)
                # 403/429 可能是限流，等一下再来
                if e.code in (403, 429, 500, 502, 503):
                    time.sleep(2 + 2 * attempt)
                    continue
                raise RuntimeError(last)
            except Exception as e:                       # 网络抖动
                last = str(e)
                time.sleep(2 + 2 * attempt)
        raise RuntimeError("多次重试仍失败：%s" % last)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True, help="owner/name")
    ap.add_argument("--token", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--branch", default="main")
    ap.add_argument("--message", default="翎 (Ling) 首次发布")
    ap.add_argument("--orphan", action="store_true", help="忽略已有分支，把历史压成单个提交（空仓库必须先有一个初始提交，GitHub 才允许写 blob）")
    ap.add_argument("--author-name", default=None)
    ap.add_argument("--author-email", default=None)
    a = ap.parse_args()

    gh = GH(a.token)
    root = os.path.abspath(a.src)
    files = walk(root)
    print("收集 %d 个文件" % len(files))

    # 先看远端现状：内容相同的 blob 直接复用（GitHub 的对象是内容寻址的）
    head_sha = None
    remote_blobs = {}
    try:
        ref = gh.call("GET", "/repos/%s/git/ref/heads/%s" % (a.repo, a.branch))
        head_sha = ref["object"]["sha"]
        print("  远端 %s = %s" % (a.branch, head_sha[:8]))
        try:
            tr = gh.call("GET", "/repos/%s/git/trees/%s?recursive=1" % (a.repo, head_sha))
            for e in tr.get("tree", []):
                if e.get("type") == "blob":
                    remote_blobs[e["path"]] = e["sha"]
        except RuntimeError:
            pass
    except RuntimeError:
        print("  远端还没有 %s（首个提交）" % a.branch)

    tree = []
    total = 0
    reused = 0
    t0 = time.time()
    for i, (rel, full) in enumerate(files, 1):
        data = open(full, "rb").read()
        total += len(data)
        local_sha = hashlib.sha1(b"blob %d\x00" % len(data) + data).hexdigest()
        if remote_blobs.get(rel) == local_sha:
            sha = local_sha
            reused += 1
        else:
            sha = gh.call("POST", "/repos/%s/git/blobs" % a.repo,
                          {"content": base64.b64encode(data).decode(), "encoding": "base64"})["sha"]
        tree.append({"path": rel, "mode": "100644", "type": "blob", "sha": sha})
        if i % 25 == 0 or i == len(files):
            print("  处理 %d/%d（%.1f%%）  %.0fs" % (i, len(files), 100.0 * i / len(files), time.time() - t0))
    print("blob：复用 %d 个，上传 %d 个，共 %.2f MB" % (reused, len(files) - reused, total / 1048576))

    print("建树 …")
    tree_sha = gh.call("POST", "/repos/%s/git/trees" % a.repo, {"tree": tree})["sha"]
    print("  tree = %s" % tree_sha)

    # 已有分支就以它为 parent（保持历史连续），否则是首个提交
    if a.orphan:
        parent = None
        print("  --orphan：不带 parent，历史压成单个提交")
    else:
        parent = head_sha

    commit_body = {"message": a.message, "tree": tree_sha, "parents": [parent] if parent else []}
    if a.author_name:
        ident = {"name": a.author_name, "email": a.author_email or ("%s@users.noreply.github.com" % a.author_name)}
        commit_body["author"] = ident
        commit_body["committer"] = ident
    commit_sha = gh.call("POST", "/repos/%s/git/commits" % a.repo, commit_body)["sha"]
    print("  commit = %s" % commit_sha)

    if head_sha:
        # 分支已存在：force 更新（orphan 时是改历史，非 orphan 时是快进）
        gh.call("PATCH", "/repos/%s/git/refs/heads/%s" % (a.repo, a.branch),
                {"sha": commit_sha, "force": True})
        print("  ref 已 force 更新")
    else:
        try:
            gh.call("POST", "/repos/%s/git/refs" % a.repo,
                    {"ref": "refs/heads/%s" % a.branch, "sha": commit_sha})
        except RuntimeError:
            # 竞态：别人刚建了同名 ref，退回 force 更新
            gh.call("PATCH", "/repos/%s/git/refs/heads/%s" % (a.repo, a.branch),
                    {"sha": commit_sha, "force": True})
        print("  ref 已创建")
    print("")
    print("PUSH=PASS  https://github.com/%s/tree/%s" % (a.repo, a.branch))
    print("  API 调用 %d 次" % gh.calls)
    return 0


if __name__ == "__main__":
    sys.exit(main())
