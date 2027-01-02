"""逐次记录模型、凭据和退出码，对照 Go 的 YAML、重试、故障转移语义。"""
from email.utils import formatdate
import time
import json
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from contract import HELLO, FINISH, DONE, KEY

OK = (200, HELLO + FINISH + DONE)
CUT = (200, HELLO + DONE)
FIRST, NEXT = "vendor/first", "vendor/backup"


class Gateway(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        s = self.server
        body = json.loads(self.rfile.read(n))
        i = len(s.calls)
        s.calls.append((body["model"], self.path, self.headers["Authorization"]))
        status, response, *after = s.replies[i] if i < len(s.replies) else (401, "unexpected")
        self.send_response(status)
        if after:
            self.send_header("Retry-After", str(after[0]))
        self.send_header("Content-Type", "text/event-stream" if status == 200 else "application/json")
        self.end_headers()
        self.wfile.write(response.encode())


class Fallback(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), Gateway)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.addClassCleanup(cls.server.server_close)
        cls.addClassCleanup(cls.server.shutdown)

    def check(self, replies, models, code=0, flags=("--json",), default_path=False,
              extra=None, retries=1, key=KEY, bad=False):
        s = self.server
        results = []
        for exe in (REFERENCE, CANDIDATE):
            s.replies, s.calls = replies, []
            with tempfile.TemporaryDirectory() as tmp:
                env = dict(HOME=tmp, BRAIN_LANG="en")
                cfg = Path(tmp) / ".config/brain/config.yaml" if default_path else Path(tmp) / "other.yaml"
                if not default_path:
                    env["BRAIN_CONFIG"] = str(cfg)
                cfg.parent.mkdir(parents=True, exist_ok=True)
                cfg.touch(mode=0o600)
                cfg.write_text("aliases: [\n" if bad else f"""base_url: http://127.0.0.1:{s.server_port}/gateway
api_key: '{KEY}'
default_model: fast
timeout_seconds: 5
retry_max: {retries}
aliases:
  fast:
    models: [{FIRST}, {NEXT}]
    use: "test #1"
  only:
    models:
      - {NEXT}
""")
                p = subprocess.run([exe, "ask", *flags, "check"], cwd=tmp,
                                   env={**env, **(extra or {})}, input="", text=True,
                                   capture_output=True, timeout=8)
            self.assertEqual(p.returncode, code, (exe, p.stdout, p.stderr))
            self.assertNotIn(KEY, p.stdout + p.stderr)
            self.assertNotIn(key, p.stdout + p.stderr)
            self.assertEqual(s.calls, [(m, "/gateway/v1/chat/completions", "Bearer " + key)
                                       for m in models])
            if "--stream" in flags:
                self.assertEqual(p.stdout, "hello")
                continue
            obj = json.loads(p.stdout)
            obj.pop("latency_ms", None)
            if code:
                self.assertTrue(obj["error"].pop("message"))
                self.assertEqual(obj["error"]["code"], code)
            results.append(obj)
        if results:
            self.assertEqual(*results)

    def test_config(self):
        self.check([], [], flags=("--dry-run",))
        self.check([OK], [FIRST], default_path=True)
        self.check([OK], [NEXT], extra={"BRAIN_DEFAULT_MODEL": "only", "BRAIN_API_KEY": "override"}, key="override")
        self.check([OK], ["literal"], flags=("--json", "-m", "literal"), extra={"BRAIN_DEFAULT_MODEL": "only"})
        self.check([], [], 7, bad=True)

    def test_localhost(self):
        self.check([OK], [FIRST], extra={
            "BRAIN_BASE_URL": f"http://localhost:{self.server.server_port}/gateway",
            "HTTP_PROXY": "http://127.0.0.1:1", "http_proxy": "http://127.0.0.1:1",
        })

    def test_date_budget(self):
        self.check([(429, "{}", formatdate(time.time() + 120, usegmt=True))], [FIRST], 4)

    def test_failover(self):
        self.check([(404, "{}"), OK], [FIRST, NEXT])
        self.check([(500, "{}"), OK], [FIRST, NEXT], retries=0)
        self.check([(404, "{}"), (404, "{}")], [FIRST, NEXT], 5)

    def test_retry(self):
        self.check([(500, "{}"), OK], [FIRST, FIRST])
        self.check([CUT, OK], [FIRST, FIRST])
        self.check([(429, "{}", 20)], [FIRST], 4)

    def test_no_replay(self):
        self.check([(401, "{}")], [FIRST], 2)
        self.check([(403, "{}")], [FIRST], 2)
        self.check([CUT], [FIRST], 5, flags=("--stream",))


if __name__ == "__main__":
    REFERENCE, CANDIDATE = [str(Path(p).resolve(strict=True)) for p in sys.argv[1:3]]
    unittest.main(argv=[sys.argv[0], *sys.argv[3:]], verbosity=2)
