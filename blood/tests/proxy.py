"""用本机 CONNECT 代理和临时 CA 验证 slim 的环境代理与 NO_PROXY。"""
import json
import ssl
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from contract import DONE, FINISH, HELLO, KEY
from tls import ROOTS, certificate_files


class Endpoint(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_CONNECT(self):
        self.server.tunnels.append((self.path, self.headers.get("Authorization")))
        self.send_response_only(200, "Connection Established")
        self.end_headers()
        self.wfile.flush()
        with self.server.ctx.wrap_socket(self.connection, server_side=True) as sock:
            Endpoint(sock, self.client_address, self.server)

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append((self.path, self.headers.get("Authorization")))
        data = (HELLO + FINISH + DONE).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.write(data)


def test(binary, tmp):
    host = "gateway.invalid"
    certificate_files(tmp, [host])
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(tmp / (host + ".pem"), tmp / "server.key")
    with ThreadingHTTPServer(("127.0.0.1", 0), Endpoint) as server:
        server.ctx = ctx
        threading.Thread(target=server.serve_forever, daemon=True).start()
        cfg = tmp / "cfg"
        cfg.write_text("retry_max: 0\n")
        env = dict(HOME=str(tmp), BRAIN_CONFIG=str(cfg), BRAIN_API_KEY=KEY,
                   HTTPS_PROXY=f"http://127.0.0.1:{server.server_port}",
                   BRAIN_BASE_URL=f"https://{host}/v1")
        for bypass in ("", host):
            server.tunnels, server.requests = [], []
            cmd = ["bwrap", "--ro-bind", "/", "/", "--ro-bind", tmp / "ca.pem", ROOTS,
                   "--", binary, "ask", "-m", "test", "--json", "--timeout", "4", "hello"]
            p = subprocess.run(cmd, input="", text=True, env=dict(env, NO_PROXY=bypass),
                               capture_output=True, timeout=10, cwd=tmp)
            assert KEY not in p.stdout + p.stderr
            if bypass:
                assert p.returncode != 0 and not server.tunnels and not server.requests
            else:
                assert p.returncode == 0 and json.loads(p.stdout)["content"] == "hello", p.stderr
                assert server.tunnels == [(host + ":443", None)]
                assert server.requests == [("/v1/chat/completions", "Bearer " + KEY)]
        server.shutdown()
    print("OK  authenticated TLS inside CONNECT, no gateway key in proxy request, NO_PROXY")


if __name__ == "__main__":
    if not __debug__:
        sys.exit("assertions required")
    with tempfile.TemporaryDirectory() as path:
        test(Path(sys.argv[1]).resolve(strict=True), Path(path))
