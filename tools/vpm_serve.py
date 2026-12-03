#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_serve.py —— 本地 HTTP **验收夹具**（vpm 仓库用，纯标准库，零第三方依赖）

这是什么
    把 `--root` 目录当成 vpm 仓库静态托管，给 QEMU 里跑的 vpm/商店用
    `http://10.0.2.2:<port>/<src>/Packages` 拉索引、`/<src>/<file>.vpm` 拉包。
    绑 **0.0.0.0**（QEMU slirp 的 10.0.2.2 是宿主回环别名，绑 127.0.0.1 也能通，
    绑 0.0.0.0 则同时覆盖局域网/端口转发场景）。

目录约定（三个源，name 不重复）
    <root>/native/Packages   -> sources.list 里 type=native  的源
    <root>/linux/Packages    -> type=linux
    <root>/windows/Packages  -> type=windows
    ★ 目录名 = 源类型（约定，`--fixture-sources` 会照这个建目录）。名字重复会在
      启动体检里如实告警（同一份 sources.list 里重名 vpm 自己也会报错，见 vp_src.c）。

v0.14.0 新增的四件能力（都是为了**负向判据**能成立，不是装饰）
  ① **ETag / Last-Modified + 304**
     每个静态文件都有强 ETag（内容 sha256 前 16 位 hex，带双引号）与 Last-Modified。
     按 RFC 7232 实现条件请求：有 `If-None-Match` 就先比它（支持 `*` / 逗号列表 / `W/`），
     命中回 **304 且无正文**（不带 Content-Length）；否则再看 `If-Modified-Since`。
     ★ 「刷新全程没有任何包体 GET」「304 无正文下载」这两条负向判据就靠它 + ③ 的日志。
  ② **每请求一条 JSON 日志**（`--log`；默认 `<root>/.vpm_serve_log.jsonl`）
     字段：n/ts/method/path/src/status/body/clen/inm/ims/etag/lastmod/fault。
     `body` 是**真正写出去的正文字节数**（304 恒为 0），测试据此判「304 没有正文下载」。
     stdout 仍打老的 `[VPM-SERVE] GET /x 200 1234` 一行（向后兼容，别改格式）。
  ③ **不停机改源**（管理端点 `POST /__ctl`，或 `--ctl-file` 轮询控制文件）
     `{"op":"upsert","source":"native","stanza":"Package: x\\n..."}`  新增/替换一条 stanza
     `{"op":"delete","source":"native","package":"x"}`                  下架一条 stanza
     `{"op":"packages","source":"native","text":"..."}`                 整份替换 Packages
     `{"op":"fault","source":"linux","mode":"500|404|302|corrupt|truncate|none"}`
     `{"op":"reset_faults"}` / `{"op":"note","text":"..."}`（往日志里打标记）
     改完立即生效（改的是磁盘上的 Packages 文件 + 本进程内存里的故障表，服务不停）。
  ④ **故障模式**（反向对照用）
     * `500`     该源的任何文件都返回 500（模拟服务端炸了）
     * `404`     返回 404（模拟源路径被挪走）
     * `302`     302 -> `/<src>/__redirect-missing`（拿来验「302 不许当 200 解析空 body」）
     * `corrupt` 200，但正文被写坏：第一行塞一条没有 `:` 的行（vpm 会报 stanza 格式错）
     * `truncate` 200，但只给前 200 B（半个 stanza，验「截断不许当成功」）

格式契约在哪
    不涉及包格式：这里只做静态文件服务。索引文本的形状由 user/vpm/vpm.h『三个真源』② 定义，
    由 tools/vpm_repo.py（真包）或 tools/vpm_big_index.py（5000 条假索引）生成。

怎么跑
    py -3 tools/vpm_serve.py --root build64/vpmrepo --port 8765
    py -3 tools/vpm_serve.py --root <tmp>/http --fixture-sources          # 现场造三源小夹具
    py -3 tools/vpm_serve.py --root <tmp> --port 8799 --once-after 1      # 服务 1 个请求后退出
    py -3 tools/vpm_serve.py --root <tmp> --ctl-file <tmp>/ctl.json       # 用控制文件改源/故障
    客机：vpm 的 sources.list 写 http://10.0.2.2:8765/native（另外两个同理）
    自检：py -3 tools/vpm_serve.py --self-test
         （起真服务 + urllib 发请求，验 200/304/条件头/日志/改源/故障；末行 N/N PASS）
    注意宿主若配了系统 HTTP 代理，urllib 的 GET 会被代理截走（拿到代理的 404）。
    本机自测请用 urllib.request.build_opener(urllib.request.ProxyHandler({}))。
"""

import argparse
import hashlib
import io
import json
import os
import sys
import threading
import time
from email.utils import formatdate, parsedate_to_datetime
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

# ★ 控制台编码硬化（中文 Windows = cp936/gbk；tests 会把本进程的 stdout 按 UTF-8 解码）。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")
except Exception:                                          # noqa: BLE001
    pass

TAG = "[VPM-SERVE]"
CTL_PATH = "/__ctl"
SOURCE_DIRS = ("native", "linux", "windows")
FAULT_MODES = ("none", "500", "404", "302", "corrupt", "truncate")

_state = {
    "lock": threading.Lock(),
    "count": 0,          # 已服务请求数（/__ctl 不计入 --once-after）
    "limit": 0,
    "server": None,
    "root": "",
    "log": None,         # 日志文件对象（append，逐行 flush）
    "log_path": "",
    "faults": {},        # {source: mode}
    "ctl_file": None,    # 控制文件路径（每次请求前 mtime 变了就应用）
    "ctl_mtime": None,
    "etag_cache": {},    # {abspath: (mtime_ns, size, sha256hex)}
}


# ==================== 小工具 ====================
def _eprint(*a):
    print(*a, file=sys.stderr, flush=True)


def _src_of(path):
    """`/native/Packages` -> `native`；不是三源之一就返回 ""。"""
    p = path.split("?", 1)[0].lstrip("/")
    seg = p.split("/", 1)[0]
    return seg if seg in SOURCE_DIRS else ""


def _file_sha(path):
    """内容 sha256（带 (mtime,size) 缓存：5000 条 Packages ≈ 400 KB，每请求重算也无所谓，
    但缓存能让 304 密集的刷新波形不抖）。"""
    try:
        st = os.stat(path)
    except OSError:
        return None
    key = os.path.abspath(path)
    with _state["lock"]:
        hit = _state["etag_cache"].get(key)
    if hit and hit[0] == st.st_mtime_ns and hit[1] == st.st_size:
        return hit[2]
    h = hashlib.sha256()
    try:
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(65536), b""):
                h.update(chunk)
    except OSError:
        return None
    dig = h.hexdigest()
    with _state["lock"]:
        _state["etag_cache"][key] = (st.st_mtime_ns, st.st_size, dig)
    return dig


def _etag_for(path):
    dig = _file_sha(path)
    return '"%s"' % dig[:16] if dig else None


def _etag_matches(inm, etag):
    """If-None-Match 的匹配规则（RFC 7232 §3.2，弱比较）：`*` / 逗号列表 / W/"…"。"""
    if not inm:
        return False
    if inm.strip() == "*":
        return True
    want = etag.strip()
    if want[:2] in ("W/", "w/"):
        want = want[2:]
    for tok in inm.split(","):
        t = tok.strip()
        if not t:
            continue
        if t[:2] in ("W/", "w/"):
            t = t[2:]
        if t == want:
            return True
    return False


def _ims_not_modified(ims, mtime):
    """If-Modified-Since：HTTP 日期精确到秒；mtime 截到秒比较。解析不了就当不命中。"""
    if not ims:
        return False
    try:
        dt = parsedate_to_datetime(ims)
    except (TypeError, ValueError):
        return False
    if dt is None:
        return False
    try:
        return int(mtime) <= int(dt.timestamp())
    except (OverflowError, ValueError, OSError):
        return False


def _stanza_blocks(text):
    """Packages 文本 -> (header_lines, [stanza_text])。注释/空行开头的块算文件头。"""
    header, stanzas, cur = [], [], []
    for line in text.splitlines():
        if not line.strip():
            if cur:
                block = "\n".join(cur)
                (header if block.lstrip().startswith("#") else stanzas).append(block)
                cur = []
            continue
        cur.append(line)
    if cur:
        block = "\n".join(cur)
        (header if block.lstrip().startswith("#") else stanzas).append(block)
    return header, stanzas


def _render_packages(header, stanzas):
    out = list(header) + list(stanzas)
    return "\n\n".join(out) + "\n"


def _stanza_name(stanza):
    for line in stanza.splitlines():
        if line.lower().startswith("package:"):
            return line.split(":", 1)[1].strip()
    return ""


def _load_ctl_file():
    """`--ctl-file` 轮询：mtime 变了就把里面的 ops 应用一遍（不停机改源的第二条入口）。"""
    path = _state["ctl_file"]
    if not path:
        return
    try:
        mtime = os.stat(path).st_mtime_ns
    except OSError:
        return
    if mtime == _state["ctl_mtime"]:
        return
    _state["ctl_mtime"] = mtime
    try:
        with open(path, "r", encoding="utf-8") as f:
            doc = json.load(f)
    except (OSError, ValueError) as e:
        _eprint("%s ctl-file 读取失败（忽略本轮）：%s" % (TAG, e))
        return
    ops = doc.get("ops") if isinstance(doc, dict) else doc
    if isinstance(ops, dict):
        ops = [ops]
    for op in ops or []:
        try:
            r = apply_op(op, "ctl-file")
            print("%s ctl-file op=%s ok=%s %s"
                  % (TAG, op.get("op", "?"), r.get("ok"), r.get("detail", "")), flush=True)
        except Exception as e:                             # noqa: BLE001
            _eprint("%s ctl-file op 失败（继续服务）：%s" % (TAG, e))


# ==================== 控制面：改源 / 故障 ====================
def _src_dir(source):
    if source not in SOURCE_DIRS:
        raise ValueError("未知 source=%r（只认 %s）" % (source, "/".join(SOURCE_DIRS)))
    return os.path.join(_state["root"], source)


def _write_packages(source, text):
    d = _src_dir(source)
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, "Packages")
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:                             # 原子替换：读者永远看不到半份
        f.write(text.encode("utf-8"))
    os.replace(tmp, path)
    return path


def apply_op(op, origin="http"):
    """执行一条控制指令，返回 {"ok":bool,"detail":str,...}。不改任何全局开关，纯函数式改盘。"""
    if not isinstance(op, dict):
        raise ValueError("op 必须是 JSON 对象")
    what = (op.get("op") or "").lower()
    src = op.get("source")

    if what in ("note", "mark"):
        return {"ok": True, "detail": "note=%s" % op.get("text", "")}

    if what == "reset_faults":
        with _state["lock"]:
            _state["faults"] = {}
        return {"ok": True, "detail": "faults 已清空"}

    if what in ("fault", "fault_all"):
        mode = (op.get("mode") or "none").lower()
        if mode not in FAULT_MODES:
            raise ValueError("mode=%r 只认 %s" % (mode, "|".join(FAULT_MODES)))
        with _state["lock"]:
            if what == "fault_all":
                for s in SOURCE_DIRS:
                    if mode == "none":
                        _state["faults"].pop(s, None)
                    else:
                        _state["faults"][s] = mode
                detail = "fault_all=%s" % mode
            else:
                _src_dir(src)                              # 校验 source 合法
                if mode == "none":
                    _state["faults"].pop(src, None)
                else:
                    _state["faults"][src] = mode
                detail = "fault=%s source=%s" % (mode, src)
        return {"ok": True, "detail": detail}

    if what in ("packages", "set_packages"):
        text = op.get("text")
        if not isinstance(text, str):
            raise ValueError("packages 需要 text（整份 Packages 文本）")
        path = _write_packages(src, text)
        _hdr, stz = _stanza_blocks(text)
        return {"ok": True, "detail": "packages %s stanzas=%d bytes=%d"
                % (path, len(stz), len(text.encode("utf-8")))}

    if what in ("upsert", "add"):
        stanza = op.get("stanza")
        if not isinstance(stanza, str) or not stanza.strip():
            raise ValueError("upsert 需要 stanza（一条 stanza 文本）")
        name = _stanza_name(stanza)
        if not name:
            raise ValueError("stanza 里没有 Package: 字段")
        path = os.path.join(_src_dir(src), "Packages")
        text = open(path, "r", encoding="utf-8").read() if os.path.isfile(path) else ""
        header, stanzas = _stanza_blocks(text)
        hit = False
        for i, s in enumerate(stanzas):
            if _stanza_name(s) == name:
                stanzas[i] = stanza.rstrip("\n")
                hit = True
                break
        if not hit:
            stanzas.append(stanza.rstrip("\n"))
        _write_packages(src, _render_packages(header, stanzas))
        return {"ok": True, "detail": "upsert source=%s name=%s replaced=%d stanzas=%d"
                % (src, name, 1 if hit else 0, len(stanzas))}

    if what in ("delete", "del", "remove"):
        name = op.get("package") or op.get("name")
        if not name:
            raise ValueError("delete 需要 package（包名）")
        path = os.path.join(_src_dir(src), "Packages")
        if not os.path.isfile(path):
            raise ValueError("源 %s 没有 Packages" % src)
        text = open(path, "r", encoding="utf-8").read()
        header, stanzas = _stanza_blocks(text)
        kept = [s for s in stanzas if _stanza_name(s) != name]
        if len(kept) == len(stanzas):
            return {"ok": False, "detail": "delete source=%s name=%s 没找到（未改动）"
                    % (src, name)}
        _write_packages(src, _render_packages(header, kept))
        return {"ok": True, "detail": "delete source=%s name=%s removed=%d left=%d"
                % (src, name, len(stanzas) - len(kept), len(kept))}

    raise ValueError("未知 op=%r（认 packages/upsert/delete/fault/fault_all/reset_faults/note）"
                     % what)


def _status_snapshot():
    root = _state["root"]
    out = {"ok": True, "root": root, "log": _state["log_path"],
           "requests": _state["count"], "faults": dict(_state["faults"]),
           "ctl_file": _state["ctl_file"], "sources": {}}
    for s in SOURCE_DIRS:
        p = os.path.join(root, s, "Packages")
        if os.path.isfile(p):
            st = os.stat(p)
            out["sources"][s] = {"exists": True, "bytes": st.st_size,
                                 "etag": _etag_for(p),
                                 "last_modified": formatdate(st.st_mtime, usegmt=True),
                                 "sha256": _file_sha(p)}
        else:
            out["sources"][s] = {"exists": False}
    return out


# ==================== 请求处理 ====================
class VpmHandler(SimpleHTTPRequestHandler):
    server_version = "vpm_serve/0.2"
    protocol_version = "HTTP/1.1"

    # ---------- 每请求记账 ----------
    def handle_one_request(self):
        self._vpm_code = None
        self._vpm_size = None
        self._vpm_body = None
        self._vpm_etag = None
        self._vpm_lastmod = None
        self._vpm_fault = ""
        try:
            super().handle_one_request()
        finally:
            if self._vpm_code is not None or self._vpm_body is not None:
                self._vpm_log()

    def _vpm_log(self):
        code = self._vpm_code if self._vpm_code is not None else "-"
        body = self._vpm_body
        size = body if body is not None else (self._vpm_size if self._vpm_size is not None else "-")
        path = self.path or "-"
        print("%s %s %s %s %s" % (TAG, self.command or "-", path, code, size), flush=True)
        rec = {
            "n": 0,
            "ts": round(time.time(), 3),
            "method": self.command or "-",
            "path": path,
            "src": _src_of(path),
            "status": code if isinstance(code, int) else code,
            "body": body,
            "clen": self._vpm_size,
            "inm": self.headers.get("If-None-Match") if self.headers else None,
            "ims": self.headers.get("If-Modified-Since") if self.headers else None,
            "etag": self._vpm_etag,
            "lastmod": self._vpm_lastmod,
            "fault": self._vpm_fault,
        }
        is_ctl = path.split("?", 1)[0] == CTL_PATH
        with _state["lock"]:
            _state["count"] += 1
            rec["n"] = _state["count"]
            limit = _state["limit"]
            srv = _state["server"]
        if _state["log"] is not None:
            try:
                _state["log"].write(json.dumps(rec, ensure_ascii=False) + "\n")
                _state["log"].flush()
            except (OSError, ValueError):
                pass
        if limit and not is_ctl and rec["n"] >= limit and srv is not None:
            threading.Thread(target=srv.shutdown, daemon=True).start()

    def send_response(self, code, message=None):
        self._vpm_code = code
        super().send_response(code, message)

    def send_header(self, keyword, value):
        if keyword.lower() == "content-length":
            self._vpm_size = value
        super().send_header(keyword, value)

    def log_request(self, code="-", size="-"):
        if code != "-":
            self._vpm_code = code

    def log_message(self, fmt, *args):
        pass                                               # 每个请求只留上面那一行

    def log_error(self, fmt, *args):
        _eprint("%s error: %s" % (TAG, fmt % args))

    # ---------- 控制面 ----------
    def _send_json(self, obj, code=200):
        blob = (json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
        self._send_bytes(code, blob, "application/json; charset=utf-8")

    def _send_bytes(self, code, blob, ctype, extra=None):
        try:
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(blob)))
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(blob)
                self._vpm_body = len(blob)
            else:
                self._vpm_body = 0
        except (BrokenPipeError, ConnectionResetError):
            self._vpm_body = 0

    def _handle_ctl(self):
        if self.command in ("GET", "HEAD"):
            self._send_json(_status_snapshot())
            return
        n = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(n) if n > 0 else b"{}"
        try:
            doc = json.loads(raw.decode("utf-8"))
        except ValueError as e:
            self._send_json({"ok": False, "error": "bad-json: %s" % e}, 400)
            return
        ops = doc.get("ops") if isinstance(doc, dict) and "ops" in doc else doc
        if isinstance(ops, dict):
            ops = [ops]
        if not isinstance(ops, list):
            self._send_json({"ok": False, "error": "ops 必须是 list 或单个 op 对象"}, 400)
            return
        results = []
        for op in ops:
            try:
                r = apply_op(op, "http")
            except Exception as e:                         # noqa: BLE001
                r = {"ok": False, "error": "%s: %s" % (type(e).__name__, e)}
            results.append(r)
            print("%s ctl op=%s ok=%s %s"
                  % (TAG, (op or {}).get("op", "?") if isinstance(op, dict) else "?",
                     r.get("ok"), r.get("detail") or r.get("error", "")), flush=True)
        ok = all(r.get("ok") for r in results) if results else True
        self._send_json({"ok": ok, "results": results,
                         "sources": _status_snapshot()["sources"]}, 200 if ok else 400)

    # ---------- 静态文件 + ETag/304 + 故障注入 ----------
    def _fault_mode(self, path):
        src = _src_of(path)
        if not src:
            return ""
        with _state["lock"]:
            return _state["faults"].get(src, "")

    def _apply_fault(self, mode, path):
        src = _src_of(path)
        self._vpm_fault = mode
        if mode == "500":
            self._send_bytes(500, b"vpm_serve: injected 500 (fault mode)\n",
                             "text/plain; charset=utf-8")
            return True
        if mode == "404":
            self._send_bytes(404, b"vpm_serve: injected 404 (fault mode)\n",
                             "text/plain; charset=utf-8")
            return True
        if mode == "302":
            self._send_bytes(302, b"", "text/plain; charset=utf-8",
                             {"Location": "/%s/__redirect-missing" % src})
            return True
        if mode in ("corrupt", "truncate"):
            fpath = self.translate_path(path)
            try:
                with open(fpath, "rb") as f:
                    blob = f.read()
            except OSError:
                blob = b""
            if mode == "corrupt":
                # 第一条非注释行塞一条「不是 Key: value」的行 —— vpm 的 stanza 解析器会当场报
                # `line is not 'Key: value'`，该源被判失败（而不是静默少几条）。
                blob = b"This-Line-Has-No-Colon-So-The-Stanza-Is-Broken\n" + blob
            else:
                blob = blob[:200]
            self._send_bytes(200, blob, self.guess_type(fpath))
            return True
        return False

    def send_head(self):                                   # noqa: C901  （GET/HEAD 都走这里）
        path = self.path.split("?", 1)[0]
        if path == CTL_PATH:
            self._handle_ctl()
            return None
        _load_ctl_file()
        mode = self._fault_mode(path)
        if mode and self._apply_fault(mode, path):
            return None
        fpath = self.translate_path(self.path)
        if os.path.isfile(fpath):
            st = os.stat(fpath)
            etag = _etag_for(fpath)
            lastmod = formatdate(st.st_mtime, usegmt=True)
            self._vpm_etag, self._vpm_lastmod = etag, lastmod
            inm = self.headers.get("If-None-Match") if self.headers else None
            ims = self.headers.get("If-Modified-Since") if self.headers else None
            not_mod = _etag_matches(inm, etag) if inm else _ims_not_modified(ims, st.st_mtime)
            if not_mod:
                # ★ 304：**没有正文、也没有 Content-Length**（RFC 7232 §4.1）。
                #   `_vpm_body = 0` 是「304 无正文下载」那条判据的取证字段。
                try:
                    self.send_response(304)
                    if etag:
                        self.send_header("ETag", etag)
                    self.send_header("Last-Modified", lastmod)
                    self.end_headers()
                except (BrokenPipeError, ConnectionResetError):
                    pass
                self._vpm_body = 0
                return None
            try:
                f = open(fpath, "rb")
            except OSError:
                self.send_error(404, "File not found")
                return None
            try:
                self.send_response(200)
                ctype = self.guess_type(fpath)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(st.st_size))
                if etag:
                    self.send_header("ETag", etag)
                self.send_header("Last-Modified", lastmod)
                self.end_headers()
            except (BrokenPipeError, ConnectionResetError):
                f.close()
                self._vpm_body = 0
                return None
            self._vpm_body = 0 if self.command == "HEAD" else st.st_size
            return None if self.command == "HEAD" else f
        return super().send_head()

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        if path == CTL_PATH:
            self._handle_ctl()
            return
        _load_ctl_file()
        self._send_bytes(405, b"only POST /__ctl is supported\n", "text/plain; charset=utf-8")

    def do_GET(self):
        f = self.send_head()
        if f is None:
            return
        try:
            self.copyfile(f, self.wfile)
        finally:
            f.close()

    def do_HEAD(self):
        f = self.send_head()
        if f is not None:
            f.close()

    def copyfile(self, source, outputfile):
        try:
            super().copyfile(source, outputfile)
        except (BrokenPipeError, ConnectionResetError):
            if self._vpm_body is None:
                self._vpm_body = 0


def count_stanzas(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            _h, stz = _stanza_blocks(f.read())
        return len(stz), os.path.getsize(path)
    except OSError:
        return 0, 0


# ==================== 启动 ====================
def build_server(host, port, root, log_path, once_after, ctl_file=None, quiet=False):
    handler = lambda *a, **kw: VpmHandler(*a, directory=root, **kw)   # noqa: E731
    srv = ThreadingHTTPServer((host, port), handler)
    srv.daemon_threads = True
    _state["server"] = srv
    _state["limit"] = once_after
    _state["root"] = root
    _state["ctl_file"] = os.path.abspath(ctl_file) if ctl_file else None
    if log_path:
        _state["log_path"] = os.path.abspath(log_path)
        os.makedirs(os.path.dirname(_state["log_path"]) or ".", exist_ok=True)
        _state["log"] = open(_state["log_path"], "a", encoding="utf-8", newline="\n")
    return srv


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="vpm_serve.py",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        description="vpm 仓库本地 HTTP 验收夹具（ETag/304 + 每请求 JSON 日志 + 不停机改源/造故障）。"
                    "绑 0.0.0.0，QEMU 里用 10.0.2.2 访问。",
        epilog=(
            "  每个请求打一行：[VPM-SERVE] <METHOD> <path> <code> <body 字节数>\n"
            "  --once-after N 服务满 N 个请求后退出（/__ctl 不计入；给自动化/自检用）。\n"
            "  例：py -3 tools/vpm_serve.py --root build64/vpmrepo --port 8765\n"
            "      py -3 tools/vpm_serve.py --root tmp/http --fixture-sources\n"
            "  客机：sources.list 写 http://10.0.2.2:8765/native（linux/windows 同理）\n"
            "  控制面：GET /__ctl 看状态；POST /__ctl 改源/造故障（见文件头 ③④）。\n"
        ),
    )
    ap.add_argument("--root", metavar="DIR", required=True, help="仓库根目录（静态托管；下挂 native/linux/windows）")
    ap.add_argument("--port", type=int, default=8765, help="端口（默认 8765；0 = 让系统分配）")
    ap.add_argument("--host", default="0.0.0.0", help="绑定地址（默认 0.0.0.0）")
    ap.add_argument("--once-after", type=int, default=0, metavar="N",
                    help="服务满 N 个请求后退出（0 = 一直服务；/__ctl 不计入）")
    ap.add_argument("--log", default=None, metavar="FILE",
                    help="每请求一条 JSON 的日志文件（默认 <root>/.vpm_serve_log.jsonl）")
    ap.add_argument("--ctl-file", default=None, metavar="FILE",
                    help="控制文件：mtime 变了就把里面的 ops 应用一遍（不停机改源的第二条入口）")
    ap.add_argument("--fixture-sources", action="store_true",
                    help="在 --root 下现场生成 native/linux/windows 三源小夹具（tools/vpm_big_index.py）")
    ap.add_argument("--fixture-per-source", type=int, default=4, metavar="N",
                    help="--fixture-sources 每源几条（默认 4）")
    ap.add_argument("-q", "--quiet", action="store_true", help="不打启动提示的 hint 行")
    args = ap.parse_args(argv)

    root = os.path.abspath(args.root)
    os.makedirs(root, exist_ok=True)
    if not os.path.isdir(root):
        _eprint("%s error: --root 不是目录：%s" % (TAG, root))
        return 2
    if args.port < 0 or args.port > 65535:
        _eprint("%s error: --port 越界：%d" % (TAG, args.port))
        return 2
    if args.once_after < 0:
        _eprint("%s error: --once-after 不能为负：%d" % (TAG, args.once_after))
        return 2
    log_path = args.log or os.path.join(root, ".vpm_serve_log.jsonl")

    if args.fixture_sources:
        try:
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import vpm_big_index as BIG                       # 同目录工具，只借它的渲染器
        except ImportError as e:
            _eprint("%s error: --fixture-sources 需要 tools/vpm_big_index.py：%s" % (TAG, e))
            return 2
        BIG.write_small_fixture(root, per_source=args.fixture_per_source, quiet=args.quiet)

    try:
        srv = build_server(args.host, args.port, root, log_path, args.once_after,
                           ctl_file=args.ctl_file, quiet=args.quiet)
    except OSError as e:
        _eprint("%s error: 绑定 %s:%d 失败：%s" % (TAG, args.host, args.port, e))
        return 2

    port = srv.server_address[1]
    print("%s listening %s:%d root=%s" % (TAG, args.host, port, root), flush=True)
    print("%s log %s" % (TAG, _state["log_path"]), flush=True)
    print("%s ctl %s  (GET 看状态 / POST 改源或造故障)" % (TAG, CTL_PATH), flush=True)
    for s in SOURCE_DIRS:
        p = os.path.join(root, s, "Packages")
        if os.path.isfile(p):
            n, b = count_stanzas(p)
            print("%s source type=%s dir=%s stanzas=%d bytes=%d etag=%s"
                  % (TAG, s, s, n, b, _etag_for(p)), flush=True)
        else:
            print("%s source type=%s dir=%s MISSING（%s 不存在）" % (TAG, s, s, p), flush=True)
    if not args.quiet and args.host in ("0.0.0.0", "::"):
        print("%s hint: QEMU 客机里用 http://10.0.2.2:%d/<native|linux|windows> 访问本目录"
              % (TAG, port), flush=True)
    try:
        srv.serve_forever(poll_interval=0.1)
    except KeyboardInterrupt:
        print("%s stopped by Ctrl-C" % TAG, flush=True)
    finally:
        srv.server_close()
        if _state["log"] is not None:
            try:
                _state["log"].close()
            except OSError:
                pass
        if args.once_after:
            print("%s done requests=%d log=%s"
                  % (TAG, _state["count"], _state["log_path"]), flush=True)
    return 0


# ==================== 自检（真起服务 + urllib 发请求）====================
def self_test():
    import shutil
    import tempfile
    import urllib.error
    import urllib.request

    passed = failed = 0
    fails = []

    def ck(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            passed += 1
            print("  PASS %-56s %s" % (name, detail))
        else:
            failed += 1
            fails.append(name)
            print("  FAIL %-56s %s" % (name, detail))

    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import vpm_big_index as BIG
    import threading as _th

    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    tmp = tempfile.mkdtemp(prefix="serve_")
    root = os.path.join(tmp, "http")
    log_path = os.path.join(tmp, "req.jsonl")
    ctl_path = os.path.join(tmp, "ctl.json")
    try:
        BIG.write_small_fixture(root, per_source=3, quiet=True)
        srv = build_server("127.0.0.1", 0, root, log_path, 0, ctl_file=ctl_path)
        port = srv.server_address[1]
        base = "http://127.0.0.1:%d" % port
        th = _th.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        th.start()
        try:
            # ---- ① 200 + ETag/Last-Modified ----
            r = opener.open(base + "/native/Packages")
            body = r.read()
            etag = r.headers.get("ETag")
            lastmod = r.headers.get("Last-Modified")
            ck("GET /native/Packages 200", r.status == 200, "%d B" % len(body))
            ck("有强 ETag（带双引号）", bool(etag) and etag.startswith('"') and etag.endswith('"'),
               str(etag))
            ck("ETag = 内容 sha256 前 16 位",
               etag == '"%s"' % hashlib.sha256(body).hexdigest()[:16])
            ck("有 Last-Modified（GMT 格式）",
               bool(lastmod) and lastmod.endswith("GMT"), str(lastmod))

            # ---- ② If-None-Match -> 304 无正文 ----
            req = urllib.request.Request(base + "/native/Packages",
                                         headers={"If-None-Match": etag})
            try:
                r2 = opener.open(req)
                code2, body2 = r2.status, r2.read()
            except urllib.error.HTTPError as e:
                code2, body2 = e.code, e.read()
            ck("If-None-Match 命中 -> 304", code2 == 304, "code=%d" % code2)
            ck("304 没有正文", body2 == b"", "%d B" % len(body2))

            # ---- ③ If-Modified-Since -> 304 ----
            req = urllib.request.Request(base + "/linux/Packages",
                                         headers={"If-Modified-Since": lastmod})
            try:
                r3 = opener.open(req)
                code3, body3 = r3.status, r3.read()
            except urllib.error.HTTPError as e:
                code3, body3 = e.code, e.read()
            ck("If-Modified-Since 命中 -> 304", code3 == 304, "code=%d" % code3)
            ck("304（IMS）没有正文", body3 == b"", "%d B" % len(body3))

            # ---- ④ 条件头不命中 -> 200 全量 ----
            req = urllib.request.Request(base + "/windows/Packages",
                                         headers={"If-None-Match": '"deadbeefdeadbeef"'})
            r4 = opener.open(req)
            ck("If-None-Match 不命中 -> 200", r4.status == 200, "%d B" % len(r4.read()))

            # ---- ⑤ 日志：304 的 body 必须是 0，且带条件头 ----
            time.sleep(0.2)
            recs = [json.loads(l) for l in open(log_path, encoding="utf-8").read().splitlines() if l.strip()]
            ck("日志逐请求一条（>= 4 条）", len(recs) >= 4, "%d 条" % len(recs))
            r304 = [x for x in recs if x["status"] == 304]
            ck("日志里有 304 且 body=0",
               bool(r304) and all(x["body"] == 0 for x in r304),
               str([(x["path"], x["body"]) for x in r304]))
            ck("304 的日志带 inm（条件头取证）", any(x["inm"] for x in r304))
            ck("日志带 src 字段（/native/Packages -> native）",
               any(x["src"] == "native" for x in recs))
            ck("日志能判「没有任何包体 GET」：路径全是 /<src>/Packages",
               all(x["path"].endswith("/Packages") or x["path"] == CTL_PATH for x in recs),
               str(sorted({x["path"] for x in recs})))

            # ---- ⑥ POST /__ctl：下架 / 上架 / 故障 / 状态 ----
            def ctl(op):
                data = json.dumps(op).encode("utf-8")
                req = urllib.request.Request(base + CTL_PATH, data=data,
                                             headers={"Content-Type": "application/json"},
                                             method="POST")
                try:
                    r = opener.open(req)
                    return r.status, json.loads(r.read().decode("utf-8"))
                except urllib.error.HTTPError as e:
                    return e.code, json.loads(e.read().decode("utf-8"))

            raw = opener.open(base + "/native/Packages").read().decode("utf-8")
            names = [s["Package"] for s in BIG.parse_stanzas(raw)]
            victim = names[0]
            code, res = ctl({"op": "delete", "source": "native", "package": victim})
            ck("POST /__ctl delete -> ok", code == 200 and res["ok"], str(res.get("results")))
            raw2 = opener.open(base + "/native/Packages").read().decode("utf-8")
            names2 = [s["Package"] for s in BIG.parse_stanzas(raw2)]
            ck("下架后该 stanza 真的不在了（停服？没有）",
               victim not in names2 and len(names2) == len(names) - 1,
               "%d -> %d" % (len(names), len(names2)))
            ck("下架不破坏文件头注释（『不触发安装』还在）", "不触发安装" in raw2)

            code, res = ctl({"op": "upsert", "source": "native",
                             "stanza": "Package: brand-new-pkg\nVersion: 9.9\n"
                                       "Architecture: vimtu64\nType: native\n"
                                       "Summary: added at runtime\nSize: 1\n"
                                       "Filename: pkgs/brand-new-pkg_9.9.vpm\n"
                                       "SHA256: " + "a" * 64})
            raw3 = opener.open(base + "/native/Packages").read().decode("utf-8")
            ck("upsert 新增一条（不停机）", "brand-new-pkg" in raw3 and res["ok"], str(res))

            code, res = ctl({"op": "delete", "source": "native", "package": victim})
            ck("重复 delete -> ok=False 且说清「没找到」",
               code == 400 and not res["ok"], str(res.get("results")))

            # 故障：500
            ctl({"op": "fault", "source": "linux", "mode": "500"})
            try:
                rr = opener.open(base + "/linux/Packages")
                c500 = rr.status
            except urllib.error.HTTPError as e:
                c500 = e.code
            ck("fault 500：该源任何文件都 500", c500 == 500, "code=%d" % c500)
            ck("fault 500 不影响别的源",
               opener.open(base + "/native/Packages").status == 200)
            # 故障：corrupt
            ctl({"op": "fault", "source": "linux", "mode": "corrupt"})
            bad = opener.open(base + "/linux/Packages").read().decode("utf-8")
            ck("fault corrupt：正文第一条非注释行不是 Key: value",
               bad.splitlines()[0].count(":") == 0, bad.splitlines()[0][:48])
            # 故障：truncate
            ctl({"op": "fault", "source": "linux", "mode": "truncate"})
            trunc = opener.open(base + "/linux/Packages").read()
            ck("fault truncate：只给前 200 B", len(trunc) == 200, "%d B" % len(trunc))
            # 故障：302
            ctl({"op": "fault", "source": "linux", "mode": "302"})

            class NoRedirect(urllib.request.HTTPRedirectHandler):
                def redirect_request(self, *a, **kw):
                    return None

            try:
                opener_nr = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                                       NoRedirect())
                rr = opener_nr.open(base + "/linux/Packages")
                c302 = rr.status
            except urllib.error.HTTPError as e:
                c302 = e.code
            ck("fault 302：回 302（客户端不许当 200 解析）", c302 == 302, "code=%d" % c302)
            code, res = ctl({"op": "reset_faults"})
            ck("reset_faults 后恢复 200",
               opener.open(base + "/linux/Packages").status == 200)

            # ---- ⑦ 控制文件（--ctl-file 轮询）----
            with open(ctl_path, "w", encoding="utf-8") as f:
                json.dump({"ops": [{"op": "fault", "source": "windows", "mode": "500"}]}, f)
            time.sleep(0.05)
            try:
                rr = opener.open(base + "/windows/Packages")
                cf = rr.status
            except urllib.error.HTTPError as e:
                cf = e.code
            ck("--ctl-file 轮询生效（windows -> 500）", cf == 500, "code=%d" % cf)
            with open(ctl_path, "w", encoding="utf-8") as f:
                json.dump({"ops": [{"op": "reset_faults"}]}, f)
            time.sleep(0.05)
            ck("--ctl-file 复位生效", opener.open(base + "/windows/Packages").status == 200)

            # ---- ⑧ GET /__ctl 状态快照（etag 供测试预置 mark 文件用）----
            snap = json.loads(opener.open(base + CTL_PATH).read().decode("utf-8"))
            ck("GET /__ctl 给出三源状态与 etag",
               all(s in snap["sources"] for s in SOURCE_DIRS)
               and snap["sources"]["native"]["etag"].startswith('"'),
               str(snap["sources"]["native"]["etag"]))
            ck("GET /__ctl 的 sha256 与文件一致",
               snap["sources"]["native"]["sha256"] ==
               hashlib.sha256(open(os.path.join(root, "native", "Packages"), "rb").read()).hexdigest())
        finally:
            srv.shutdown()
            srv.server_close()
            if _state["log"] is not None:
                _state["log"].close()
                _state["log"] = None
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    total = passed + failed
    print("\nvpm_serve self-test: %d/%d PASS" % (passed, total))
    if failed:
        print("失败项： " + ", ".join(fails))
        return 1
    return 0


if __name__ == "__main__":
    if "--self-test" in sys.argv[1:]:
        sys.exit(self_test())
    sys.exit(main())
