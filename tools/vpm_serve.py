#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_serve.py —— 本地 HTTP 服务器（vpm 仓库演示用，纯标准库，零第三方依赖）

这是什么
    把 `--root` 目录当成 vpm 仓库静态托管，给 QEMU 里跑的 vpm 用
    `http://10.0.2.2:<port>/native/Packages` 拉索引、`/native/<file>.vpm` 拉包。
    绑 **0.0.0.0**（QEMU slirp 的 10.0.2.2 是宿主回环别名，绑 127.0.0.1 也能通，
    绑 0.0.0.0 则同时覆盖局域网/端口转发场景）。

格式契约在哪
    不涉及包格式：这里只做静态文件服务。索引文本的形状由
    user/vpm/vpm.h『三个真源』② 定义，由 tools/vpm_repo.py 生成。

日志（每一行一次 write，便于和 [SYSCALL] 追踪对齐）
    [VPM-SERVE] listening 0.0.0.0:8765 root=<abs>
    [VPM-SERVE] GET /native/Packages 200 1234

怎么跑
    py -3 tools/vpm_serve.py --root build64/vpmrepo --port 8765
    py -3 tools/vpm_serve.py --root <tmp> --port 8799 --once-after 1   # 服务 1 个请求后退出
    自检：起服务 → urllib 发一个 GET → 打印状态码（见 --once-after）。
    注意宿主若配了系统 HTTP 代理，urllib 的 GET 会被代理截走（拿到代理的 404）。
    本机自测请用 urllib.request.build_opener(urllib.request.ProxyHandler({}))。
"""

import argparse
import os
import sys
import threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

TAG = "[VPM-SERVE]"

_state = {
    "lock": threading.Lock(),
    "count": 0,
    "limit": 0,
    "server": None,
}


def _on_request():
    """记一次请求；到 --once-after 上限就从另一个线程触发 shutdown。"""
    with _state["lock"]:
        _state["count"] += 1
        n = _state["count"]
        limit = _state["limit"]
        srv = _state["server"]
    if limit and n >= limit and srv is not None:
        # shutdown() 会阻塞到 serve_forever 循环退出，不能在处理线程里直接调
        threading.Thread(target=srv.shutdown, daemon=True).start()


class VpmHandler(SimpleHTTPRequestHandler):
    server_version = "vpm_serve/0.1"

    # 标准库的 log_request 只在 send_response() 里被调、拿不到 body 字节数（size 恒为 '-'），
    # 所以这里只**记账**，等一个请求真正收尾时再打一行 `[VPM-SERVE] GET <path> <code> <size>`。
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

    def handle_one_request(self):
        self._vpm_code = None
        self._vpm_size = None
        try:
            super().handle_one_request()
        finally:
            if self._vpm_code is not None or self._vpm_size is not None:
                code = self._vpm_code if self._vpm_code is not None else "-"
                size = self._vpm_size if self._vpm_size is not None else "-"
                print("%s %s %s %s %s" % (TAG, self.command or "-", self.path, code, size),
                      flush=True)
                _on_request()

    def log_message(self, fmt, *args):
        # 标准库那行默认日志不要（每个请求只留上面一行）
        pass

    def log_error(self, fmt, *args):
        print("%s error: %s" % (TAG, fmt % args), file=sys.stderr, flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="vpm_serve.py",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        description="vpm 仓库本地 HTTP 服务器（演示用）。绑 0.0.0.0，QEMU 里用 10.0.2.2 访问。",
        epilog=(
            "  每个请求打一行：[VPM-SERVE] <METHOD> <path> <code> <size>\n"
            "  --once-after N 服务满 N 个请求后退出（给自动化/自检用）。\n"
            "  例：py -3 tools/vpm_serve.py --root build64/vpmrepo --port 8765\n"
            "  客机：vpm --source http://10.0.2.2:8765/native\n"
        ),
    )
    ap.add_argument("--root", metavar="DIR", required=True, help="仓库根目录（静态托管）")
    ap.add_argument("--port", type=int, default=8765, help="端口（默认 8765；0 = 让系统分配）")
    ap.add_argument("--host", default="0.0.0.0", help="绑定地址（默认 0.0.0.0）")
    ap.add_argument("--once-after", type=int, default=0, metavar="N",
                    help="服务满 N 个请求后退出（0 = 一直服务）")
    ap.add_argument("-q", "--quiet", action="store_true", help="不打启动提示的 hint 行")
    args = ap.parse_args(argv)

    root = os.path.abspath(args.root)
    if not os.path.isdir(root):
        print("%s error: --root 不是目录：%s" % (TAG, root), file=sys.stderr, flush=True)
        return 2
    if args.port < 0 or args.port > 65535:
        print("%s error: --port 越界：%d" % (TAG, args.port), file=sys.stderr, flush=True)
        return 2
    if args.once_after < 0:
        print("%s error: --once-after 不能为负：%d" % (TAG, args.once_after),
              file=sys.stderr, flush=True)
        return 2

    handler = lambda *a, **kw: VpmHandler(*a, directory=root, **kw)  # noqa: E731
    try:
        srv = ThreadingHTTPServer((args.host, args.port), handler)
    except OSError as e:
        print("%s error: 绑定 %s:%d 失败：%s" % (TAG, args.host, args.port, e),
              file=sys.stderr, flush=True)
        return 2

    srv.daemon_threads = True
    port = srv.server_address[1]
    _state["server"] = srv
    _state["limit"] = args.once_after

    print("%s listening %s:%d root=%s" % (TAG, args.host, port, root), flush=True)
    if not args.quiet and args.host in ("0.0.0.0", "::"):
        print("%s hint: QEMU 客机里用 http://10.0.2.2:%d/ 访问本目录" % (TAG, port), flush=True)
    try:
        srv.serve_forever(poll_interval=0.1)
    except KeyboardInterrupt:
        print("%s stopped by Ctrl-C" % TAG, flush=True)
    finally:
        srv.server_close()
        if args.once_after:
            print("%s done requests=%d" % (TAG, _state["count"]), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
