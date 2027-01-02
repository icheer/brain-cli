"""在 Linux amd64 上用本地镜像验收待发布 tar 包。所有写入都在临时目录中。"""
import shutil
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class Mirror(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        asset = self.path.split("/")[-1]
        if self.path != f"/{release.name}/{asset}" or not (release / asset).is_file():
            return self.send_error(404)
        self.server.calls.append(asset)
        body = (release / asset).read_bytes()
        if asset == self.server.corrupt:
            body += b"bad"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def exercise(server, root):
    version = release.name.removeprefix("v")
    slim = f"brain_{version}_linux_amd64.tar.gz"
    compat = slim.replace(".tar.gz", "_compat.tar.gz")
    tools = root / "tools"
    tools.mkdir()
    for name in ("bash sh dirname readlink uname head grep sed tr awk sha256sum tar gzip cp mv chmod rm "
                 "mkdir mktemp cat cmp ln basename id touch sort cut tail env pwd").split():
        (tools / name).symlink_to(shutil.which(name))
    # 模拟已安装 curl 命令与目标程序无法加载的 libcurl。
    broken = root / "broken"
    broken.mkdir()
    (broken / "libcurl.so.4").touch()
    env = dict(PATH=str(tools), HOME=str(root), BRAIN_GLOBAL_BIN=str(root / "global"),
               BRAIN_RELEASE_BASE=f"http://127.0.0.1:{server.server_port}",
               BRAIN_LANG="en", BRAIN_VERSION=release.name)
    skill = root / "skill with spaces"
    (skill / "bin").mkdir(parents=True)
    for name in ("SKILL.md", "bin/brain", "bin/brain.cmd", "install.sh"):
        shutil.copy2(ROOT / "skills/brain" / name, skill / name)
    shim = skill / "bin/brain"
    native = skill / "bin/.brain"
    install = skill / "install.sh"

    def run(*args, code=0, missing=False):
        server.calls = []
        e = {**env, "LD_LIBRARY_PATH": str(broken)} if missing else env
        result = subprocess.run(args, cwd=root, env=e, text=True, capture_output=True,
                                input="", timeout=30)
        assert result.returncode == code, (args, result, server.calls)
        return result.stdout

    server.corrupt = ""
    (tools / "curl").symlink_to(shutil.which("curl"))
    assert run(shim, "--version") == f"brain {version} (blood)\n"
    assert server.calls == ["SHA256SUMS", slim]
    assert run(shim, "--version") and not server.calls
    (tools / "curl").unlink()
    (tools / "wget").symlink_to(shutil.which("wget"))
    assert run(shim, "--version", missing=True) == f"brain {version} (blood compat)\n"
    assert server.calls == ["SHA256SUMS", slim, compat]
    assert run(shim, "--version", missing=True) and not server.calls
    (tools / "wget").unlink()
    (tools / "python3").symlink_to(sys.executable)
    old = native.with_suffix(".old-backup")
    native.rename(Path(str(native) + ".old"))
    run("bash", install, "--link", missing=True)
    assert server.calls == ["SHA256SUMS", compat]
    assert (root / "global/brain").resolve() == native
    Path(str(native) + ".old").unlink()
    native.rename(old)
    server.corrupt = slim
    run(shim, "--version", code=1)
    assert server.calls == ["SHA256SUMS", slim] and not native.exists()
    server.corrupt = compat
    run("bash", install, code=1, missing=True)
    assert server.calls == ["SHA256SUMS", slim, compat] and not native.exists()
    server.corrupt = ""
    run("bash", install, missing=True)
    assert native.read_bytes() == old.read_bytes()
    run("bash", install, "--uninstall")
    assert not native.exists() and shim.exists() and not server.calls
    # 缓存探测只能调用 --version，业务失败即使是 127 也不得重放。
    native.write_text('#!/bin/sh\n[ "$1" = --version ] && exit 0\necho called >> calls\nexit 127\n')
    native.chmod(0o755)
    run(shim, "draw", "test", code=127)
    assert (root / "calls").read_text() == "called\n" and not server.calls
    print("OK  slim, cached repair, compat upgrade, link, checksums, uninstall, no replay")


if __name__ == "__main__":
    if not __debug__:
        sys.exit("assertions required")
    release = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Mirror) as http:
        threading.Thread(target=http.serve_forever, daemon=True).start()
        try:
            exercise(http, Path(tmp))
        finally:
            http.shutdown()
