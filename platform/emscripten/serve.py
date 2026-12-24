#!/usr/bin/env python3
"""NimbusVN 统一 WebAssembly 启动器本地预览服务器.

用法:
    python platform/emscripten/serve.py [DIR] [PORT]        # 默认 . 8080

打开:
    http://localhost:8080/

说明:
  * 服务目录应为统一启动器输出目录（默认 out/emscripten/web/Release）。
  * 三个内核的 wasm 模块都带 pthreads，需要 COOP/COEP 才能使用 SharedArrayBuffer。
  * .wasm 必须返回 application/wasm，否则浏览器会拒绝流式编译。
  * 游戏库与存档保存在浏览器 IndexedDB 中，跟服务器目录无关；换浏览器配置会清空。
"""
import functools
import http.server
import os
import socketserver
import sys

MIME = {
    ".wasm": "application/wasm",
    ".js": "text/javascript",
    ".mjs": "text/javascript",
    ".html": "text/html; charset=utf-8",
    ".data": "application/octet-stream",
    ".pfs": "application/octet-stream",
    ".xp3": "application/octet-stream",
    ".json": "application/json",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".ogg": "audio/ogg",
    ".mp4": "video/mp4",
}


class Handler(http.server.SimpleHTTPRequestHandler):
    def guess_type(self, path):
        ext = os.path.splitext(path)[1].lower()
        return MIME.get(ext) or super().guess_type(path)

    def end_headers(self):
        # pthreads / SharedArrayBuffer 需要 COOP/COEP
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def log_message(self, fmt, *args):
        sys.stderr.write("[serve] " + (fmt % args) + "\n")


def main():
    directory = sys.argv[1] if len(sys.argv) > 1 else "."
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 8080
    handler = functools.partial(Handler, directory=directory)
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("", port), handler) as httpd:
        print(f"[serve] {os.path.abspath(directory)} -> http://localhost:{port}/index.html")
        print(f"[serve] 打开: http://localhost:{port}/")
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\n[serve] bye")


if __name__ == "__main__":
    main()
