"""Linux 本机 TLS 验收。以只读挂载给子进程设置临时 CA，宿主信任库不变。"""
import json
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
from http.server import ThreadingHTTPServer
from pathlib import Path
from socket import socket

from contract import DONE, FINISH, HELLO, KEY, MODEL, Gateway

ROOTS = "/etc/ssl/certs/ca-certificates.crt"


def certificate_files(tmp, names=("localhost", "mismatch.invalid")):
    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=tmp, check=True, stderr=subprocess.PIPE)

    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=Brain Test CA", "-addext", "basicConstraints=critical,CA:TRUE",
            "-keyout", "ca.key", "-out", "ca.pem")
    openssl("req", "-new", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost",
            "-keyout", "server.key", "-out", "server.csr")
    for name in names:
        (tmp / "extensions").write_text(
            f"subjectAltName=DNS:{name}\nbasicConstraints=CA:FALSE\n"
            "keyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n")
        openssl("x509", "-req", "-days", "1", "-in", "server.csr", "-out", name + ".pem",
                "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial", "-extfile", "extensions")


def check(binary, tmp, name, trusted, redirect=None):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    ctx.load_cert_chain(tmp / (name + ".pem"), tmp / "server.key")
    with ThreadingHTTPServer(("127.0.0.1", 0), Gateway) as s:
        s.socket = ctx.wrap_socket(s.socket, server_side=True)
        s.requests, s.parts, s.status = [], [HELLO + FINISH + DONE], 200
        if redirect:
            s.status = 307
            s.location = redirect
            s.parts = ['{"error": "unexpected redirect"}']
        s.delay_headers = False
        s.release = threading.Event()
        active = tmp / "config.yaml"
        active.touch(mode=0o600)
        active.write_text("retry_max: 0\n")
        env = dict(HOME=str(tmp), BRAIN_CONFIG=str(active), BRAIN_DEFAULT_MODEL=MODEL, BRAIN_API_KEY=KEY,
                   BRAIN_BASE_URL=f"https://localhost:{s.server_port}/v1")
        cmd = [binary, "ask", "--json", "--timeout", "5", "hello"]
        if trusted:
            cmd = [shutil.which("bwrap"), "--ro-bind", "/", "/", "--ro-bind",
                   str(tmp / "ca.pem"), ROOTS, "--", *cmd]
        threading.Thread(target=s.serve_forever, daemon=True).start()
        try:
            p = subprocess.run(cmd, cwd=tmp, env=env, capture_output=True, text=True, timeout=10)
        finally:
            s.shutdown()
        assert KEY not in p.stdout + p.stderr
        obj = json.loads(p.stdout)
        if redirect:
            assert p.returncode == 5 and obj["error"]["upstream_status"] == 307, (obj, p.stderr)
            assert len(s.requests) == 1
        elif trusted and name == "localhost":
            assert p.returncode == 0 and obj["content"] == "hello", (obj, p.stderr)
            assert len(s.requests) == 1
            path, headers, body = s.requests[0]
            assert path == "/v1/chat/completions" and json.loads(body)["stream"] is True
            assert headers["Authorization"] == "Bearer " + KEY
        else:
            assert p.returncode == 5 and obj["error"]["type"] == "network", (obj, p.stderr)
            assert not s.requests
        print(f"OK  TLS 1.3  SAN={name}  test CA={trusted}  status={s.status}  POST={len(s.requests)}")


if __name__ == "__main__":
    if not __debug__ or not shutil.which("bwrap") or not Path(ROOTS).is_file():
        sys.exit("需要 Linux、bubblewrap、Debian CA 路径及 Python 默认断言模式")
    exe = str(Path(sys.argv[1]).resolve(strict=True))
    with tempfile.TemporaryDirectory() as d:
        root = Path(d)
        certificate_files(root)
        check(exe, root, "localhost", False)
        check(exe, root, "localhost", True)
        check(exe, root, "mismatch.invalid", True)
        # 实验版的独立策略。监听降级目的端，任何连接都表示跟随了跳转。
        if "--no-downgrade" in sys.argv:
            with socket() as sink:
                sink.bind(("127.0.0.1", 0))
                sink.listen()
                sink.settimeout(0.1)
                check(exe, root, "localhost", True, f"http://127.0.0.1:{sink.getsockname()[1]}/")
                try:
                    conn, _ = sink.accept()
                except TimeoutError:
                    print("OK  no plaintext connection")
                else:
                    conn.close()
                    raise AssertionError("unexpected plaintext connection")
