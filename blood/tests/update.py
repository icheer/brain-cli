"""在无外网的 Linux 命名空间中，使用私有 CA、模拟发布 API 和临时安装器验收更新。"""
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from tls import ROOTS, certificate_files


class Release(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        self.server.paths.append(self.path)
        if self.server.limited:
            if self.path == "/icheer/brain-cli/releases/latest":
                self.send_response(302)
                self.send_header("Location", "https://github.com/icheer/brain-cli/releases/tag/v99.0.0")
                self.server.forwarded = self.headers.get("Authorization")
            else:
                self.send_response(429)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = b'{"tag_name":"v99.0.0"}'
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def exercise(root):
    assert os.readlink("/proc/self/ns/net") != os.environ["OUTSIDE_NET"]
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(root / "api.github.com.pem", root / "server.key")
    with ThreadingHTTPServer(("127.0.0.1", 443), Release) as server:
        server.paths = []
        server.limited = False
        server.forwarded = "missing"
        server.socket = ctx.wrap_socket(server.socket, server_side=True)
        redirect = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        redirect.load_cert_chain(root / "github.com.pem", root / "server.key")

        def choose_cert(sock, host, context):
            if host == "github.com":
                sock.context = redirect

        ctx.set_servername_callback(choose_cert)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        skill = root / "skill with spaces"
        exe = skill / "bin/brain"
        marker = skill / "called"
        original = exe.read_bytes()
        env = dict(HOME=str(root), PATH="/usr/bin:/bin", BRAIN_LANG="en", BRAIN_CONFIG=str(root / "cfg"))
        for mode, code in (("check", 0), ("limited", 0), ("rollback", 37), ("partial", 38), ("upgrade", 0)):
            server.limited = mode == "limited"
            args = [exe, "update", "--skill-dir", skill]
            if mode in ("check", "limited"):
                args.append("--check")
            p = subprocess.run(args, cwd=skill, capture_output=True, text=True,
                               timeout=12, env={**env, "TEST_MODE": mode, "GH_TOKEN": "fake-test-token"})
            assert p.returncode == code, (mode, p.returncode, p.stdout, p.stderr)
            if mode in ("check", "limited"):
                assert "99.0.0" in p.stdout and not marker.exists(), p.stdout
            else:
                assert marker.read_text() == mode
            assert exe.read_bytes() == (b"new-version" if mode == "upgrade" else original)
            assert not Path(str(exe) + ".old").exists()
        api = "/repos/icheer/brain-cli/releases/latest"
        assert server.paths == [api, api, "/icheer/brain-cli/releases/latest", api, api, api], server.paths
        assert server.forwarded is None, "credential forwarded to redirect probe"
        server.shutdown()
    print("OK  isolated update check, exit propagation, rollback and replacement")


def test(binary):
    with tempfile.TemporaryDirectory() as d:
        root = Path(d)
        certificate_files(root, ["api.github.com", "github.com"])
        (root / "hosts").write_text("127.0.0.1 localhost api.github.com github.com\n")
        skill = root / "skill with spaces"
        (skill / "bin").mkdir(parents=True)
        (skill / "SKILL.md").touch()
        (skill / "install.sh").write_text("""#!/bin/bash
set -eu
cd "$(dirname "$0")"
printf %s "$TEST_MODE" > called
if [[ "$TEST_MODE" == rollback ]]; then exit 37; fi
printf new-version > bin/brain
if [[ "$TEST_MODE" == partial ]]; then exit 38; fi
""")
        (skill / "install.sh").chmod(0o700)
        shutil.copy2(binary, skill / "bin/brain")
        subprocess.run(["bwrap", "--unshare-net", "--die-with-parent", "--ro-bind", "/", "/",
                        "--bind", d, d, "--ro-bind", str(root / "hosts"), "/etc/hosts",
                        "--ro-bind", str(root / "ca.pem"), ROOTS, "--", sys.executable,
                        str(Path(__file__).resolve()), "--inside", d], check=True,
                       env={"PATH": "/usr/bin:/bin", "OUTSIDE_NET": os.readlink("/proc/self/ns/net")})


if __name__ == "__main__":
    if not __debug__:
        sys.exit("assertions required")
    if sys.argv[1] == "--inside":
        exercise(Path(sys.argv[2]))
    else:
        test(Path(sys.argv[1]).resolve(strict=True))
