"""跨命令黑盒验收。所有网关、配置、图片、编辑器与安装目录都在本机临时环境中。"""
import base64
import json
import re
import signal
import subprocess
import sys
import tempfile
import threading
import unittest
from email.parser import BytesParser
from email.policy import default
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from contract import HELLO, FINISH, DONE, KEY

IMAGE = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII="
PNG = base64.b64decode(IMAGE)
MODELS = ["test/alpha", "test/beta"]
DRAW_KEY = "image-test-only"
DECIDE_KEY = "decision-test-only"


class Gateway(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def handle_call(self):
        s = self.server
        raw = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        path = urlsplit(self.path)
        if self.headers.get_content_type() == "multipart/form-data":
            msg = BytesParser(policy=default).parsebytes(
                b"Content-Type: " + self.headers["Content-Type"].encode() + b"\r\n\r\n" + raw)
            body = {p.get_param("name", header="content-disposition"):
                    (base64.b64encode(p.get_payload(decode=True)).decode()
                     if p.get_filename() else p.get_content()) for p in msg.iter_parts()}
        else:
            body = json.loads(raw) if raw else {}
        model = body.get("model", "")
        with s.lock:
            s.calls.append((path, self.headers, body))
            n = len(s.calls)
        if s.pause_at == n:
            s.paused.set()
            s.release.wait(timeout=5)
        if s.barrier and n <= 2:
            try:
                s.barrier.wait(timeout=3)
            except threading.BrokenBarrierError:
                s.serial = True
        status = 200
        ctype = "application/json"
        if s.rate_limit:
            status, reply = 429, {"error": {"message": "busy"}}
        elif s.fail or model == "test/bad":
            status, reply = 500, {"error": {"message": "mock failure"}}
        elif path.path.endswith("/models"):
            reply = {"data": [{"id": name} for name in reversed(MODELS)]}
        elif path.path.endswith("/chat/completions"):
            ctype = "text/event-stream"
            reply = (HELLO + FINISH + DONE).encode()
        elif path.path.endswith("/systemone"):
            reply = {"answers": {"z": {"answer": True}, "a": {"answer": False}},
                     "usage": {"total_tokens": 6}, "model": "decider"}
        elif path.path.endswith(":generateContent"):
            part = {"inlineData": {"mimeType": "image/png", "data": IMAGE}}
            reply = {"candidates": [{"content": {"parts": [part]}}]}
        elif "/images/" in path.path:
            reply = {"data": [{"b64_json": IMAGE, "revised_prompt": "sun"}]}
        else:
            status, reply = 404, {"error": {"message": "unexpected path"}}
        if not isinstance(reply, bytes):
            reply = json.dumps(reply).encode()
        self.send_response(status)
        if status == 429:
            self.send_header("Retry-After", "30")
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        try:
            self.wfile.write(reply)
        except (BrokenPipeError, ConnectionResetError):
            pass

    do_GET = do_POST = handle_call


def stable(value):
    if isinstance(value, list):
        return [stable(x) for x in value]
    if isinstance(value, dict):
        return {k: stable(v) for k, v in value.items() if k not in {"latency_ms", "saved_path"}}
    return value


class Commands(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        s = cls.s = ThreadingHTTPServer(("127.0.0.1", 0), Gateway)
        s.lock = threading.Lock()
        threading.Thread(target=s.serve_forever, daemon=True).start()
        cls.addClassCleanup(s.server_close)
        cls.addClassCleanup(s.shutdown)
        cls.url = f"http://127.0.0.1:{s.server_port}"
        fixtures = Path(__file__).with_name("commands.json").read_text(encoding="utf-8")
        cls.cases = json.loads(fixtures.replace("{gateway}", cls.url))

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.cfg = self.home / "config.yaml"
        self.cfg.touch(mode=0o600)
        self.cfg.write_text(f"""base_url: {self.url}/v1
api_key: {KEY}
default_model: panel
retry_max: 0
timeout_seconds: 7
aliases:
  panel:
    models: [{', '.join(MODELS)}]
    use: test
decide:
  base_url: {self.url}/decision
  api_key: {DECIDE_KEY}
  model: decider
draw:
  base_url: {self.url}/art/v1
  api_key: {DRAW_KEY}
  model: illustrator
""")
        (self.home / "data.txt").write_text("note <x> & y\n")
        (self.home / "tiny.png").write_bytes(PNG)
        self.s.rate_limit = False
        self.s.paused, self.s.release, self.s.pause_at = threading.Event(), threading.Event(), None
        self.s.calls, self.s.fail, self.s.barrier, self.s.serial = [], False, None, False

    def invoke(self, *args, stdin="", code=0, extra=None):
        env = dict(HOME=str(self.home), BRAIN_CONFIG=str(self.cfg),
                   BRAIN_LANG="en", PATH="/usr/bin:/bin")
        p = subprocess.run([CANDIDATE, *args], cwd=self.home, env={**env, **(extra or {})},
                           text=True, input=stdin, capture_output=True, timeout=12)
        for secret in (KEY, DRAW_KEY, DECIDE_KEY):
            self.assertNotIn(secret, p.stdout + p.stderr, args)
        self.assertEqual(p.returncode, code, (args, p.stdout[:300], p.stderr[:420]))
        if "--json" in args or "--dry-run" in args:
            self.assertEqual(len(p.stdout.splitlines()), 1, (args, p.stdout[:300]))
            return json.loads(p.stdout)
        return p.stdout

    def check_case(self, name):
        case = self.cases[name]
        reply = self.invoke(*case["args"], stdin=case.get("stdin", ""))
        self.assertEqual(stable(reply), case["stdout"], name)
        calls = [{"path": path.path, "body": body} for path, _, body in self.s.calls]
        self.assertEqual(calls, case.get("requests", []), name)
        return reply

    def test_help(self):
        for cmd in ("", "ask", "compare", "council", "draw", "decide", "models", "init", "ping",
                    "update", "config", "config set", "config get", "config list", "config path", "config edit"):
            for lang in ("zh", "en"):
                with self.subTest(cmd=cmd, lang=lang):
                    help_text = self.invoke(*cmd.split(), "--help", extra={"BRAIN_LANG": lang})
                    self.assertIn("brain " + cmd, help_text)
                    self.assertIn("Usage:", help_text)
                    self.assertEqual(bool(re.search(r"[一-鿿]", help_text.splitlines()[0])), lang == "zh")
        self.assertIn("brain", self.invoke("--version"))
        self.assertFalse(self.s.calls)

    def test_skill(self):
        skill = Path(__file__).resolve().parents[2] / "skills/brain/SKILL.md"
        text = skill.read_text(encoding="utf-8")
        self.assertTrue(text.startswith("---\nname: brain\ndescription: "))
        description = json.loads(text.splitlines()[2].removeprefix("description: "))
        self.assertEqual(text.splitlines()[3], "---")
        self.assertRegex(description, "[一-鿿]")
        for token in ("Use for", "ask", "compare", "council", "decide", "draw"):
            self.assertIn(token, description)
        self.assertNotIn('$(dirname "$SKILL_DIR")/install.sh', text)
        for token in ("## `council` Quick Reference", "--blind", "brain update", "--uninstall",
                      "</dev/null", "require_finish_reason"):
            self.assertIn(token, text)
        commands = set()
        for block in re.findall(r"^```bash\n(.*?)^```", text, re.M | re.S):
            commands.update(re.findall(r"(?:^|[|;&(])\s*brain\s+([a-z][a-z0-9_-]*)", block, re.M))
        self.assertIn("ask", commands)
        for cmd in sorted(commands):
            self.assertIn("brain " + cmd, self.invoke(cmd, "--help"))
        self.assertFalse(self.s.calls)

    def test_dry_run(self):
        for name in ("attachments", "extras", "compare", "snake", "rotate", "questions", "openai", "gemini", "pipe"):
            with self.subTest(name=name):
                self.check_case(name)

    def test_flags(self):
        for name in ("bool", "short", "long_value", "short_value", "separator", "draw_flags", "decide_flags"):
            with self.subTest(name=name):
                self.check_case(name)

    def test_extra_wire(self):
        self.check_case("extra_wire")
        self.assertEqual(self.s.calls[0][1]["X-Test"], "ok")

    def test_compare(self):
        self.s.barrier = threading.Barrier(2)
        result = self.invoke("compare", "-m", "panel", "--json", "--blind", "one")
        self.assertEqual([r["model"] for r in result["responses"]], ["Model_A", "Model_B"])
        self.assertTrue(all(r["ok"] for r in result["responses"]))
        self.assertIsNone(result["error"])
        self.assertFalse(self.s.serial, "首轮未并发")
        self.assertEqual(len(self.s.calls), 2)

    def test_partial(self):
        result = self.invoke("compare", "-m", "test/bad,test/alpha", "--json", "q")
        self.assertEqual([r["ok"] for r in result["responses"]], [False, True])
        self.assertIsNone(result["error"])
        self.assertEqual(len(self.s.calls), 2)

    def test_council(self):
        self.s.barrier = threading.Barrier(2)
        result = self.invoke("council", "-m", "panel", "-r", "2", "--blind", "--json", "q")
        self.assertFalse(self.s.serial, "首轮未并发")
        self.assertEqual(result["status"], "completed")
        self.assertEqual(result["order"], "fixed")
        self.assertEqual(result["rounds_completed"], 2)
        self.assertEqual([r["speaker"] for r in result["transcript"]], ["Model_A", "Model_B"] * 2)
        self.assertEqual(len(self.s.calls), 4)
        for idx, (_, _, body) in enumerate(self.s.calls):
            messages = json.dumps(body["messages"])
            for real in MODELS:
                self.assertNotIn(real, messages)
            self.assertEqual(messages.count("hello"), 0 if idx < 2 else idx)

    def test_interrupt(self):
        # 已完成两位首轮发言，在第二轮首个请求阻塞时发 SIGINT。
        self.s.pause_at = 3
        with subprocess.Popen([CANDIDATE, "council", "--json", "-m", "panel", "q"],
                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              cwd=self.home, text=True,
                              env=dict(BRAIN_LANG="en", HOME=str(self.home), BRAIN_CONFIG=str(self.cfg))) as p:
            try:
                self.assertTrue(self.s.paused.wait(timeout=4), "未进入第二轮")
                p.send_signal(signal.SIGINT)
                out, err = p.communicate(timeout=3)
            finally:
                self.s.release.set()
                if p.poll() is None:
                    p.kill()
                    p.communicate()
        self.assertEqual(p.returncode, 130, (out, err))
        obj = json.loads(out)
        self.assertEqual(obj["status"], "interrupted")
        self.assertEqual([t["content"] for t in obj["transcript"] if t["ok"]][:2], ["hello", "hello"])
        self.assertEqual(len(self.s.calls), 3)

    def test_decide(self):
        out = self.check_case("decide")
        self.assertEqual(out["answers"]["z"]["answer"], True)
        got = self.s.calls[0]
        self.assertEqual(list(got[2]["questions"]), ["z", "a"])
        self.assertEqual(got[1]["Authorization"], "Bearer " + DECIDE_KEY)
        self.assertEqual(got[1]["X-Test"], "1")

    def test_decide_limit(self):
        self.s.rate_limit = True
        reply = self.invoke("decide", "--json", "--timeout", "4",
                            "--noul", "z=answer", "state", code=4)
        self.assertEqual(reply["error"]["code"], 4)
        self.assertEqual(len(self.s.calls), 1)

    def test_draw(self):
        paths = set()
        for name in ("generate", "edit", "gemini_image"):
            with self.subTest(name=name):
                self.s.calls.clear()
                out = self.check_case(name)
                file = Path(out["saved_path"])
                self.assertTrue(file.is_absolute())
                self.assertEqual(file.parent, self.home)
                self.assertNotIn(file, paths)
                paths.add(file)
                self.assertEqual(file.read_bytes(), PNG)
                got = self.s.calls[0]
                if name == "gemini_image":
                    self.assertEqual(got[1]["x-goog-api-key"], DRAW_KEY)
                    self.assertEqual(parse_qs(got[0].query), {"key": [DRAW_KEY]})
                else:
                    self.assertEqual(got[1]["Authorization"], "Bearer " + DRAW_KEY)

    def test_draw_failure(self):
        self.s.fail = True
        self.invoke("draw", "--json", "q", code=5)
        self.assertEqual(len(self.s.calls), 1)
        self.assertFalse(list(self.home.glob("brain-draw-*")))

    def test_models(self):
        for refresh, cached in ((False, False), (False, True), (True, False)):
            result = self.invoke("models", "--json", *(["--refresh"] if refresh else []))
            self.assertEqual(result["from_cache"], cached)
            self.assertCountEqual(result["models"], MODELS)
            self.assertEqual(result["aliases"][0]["models"], MODELS)
        self.assertEqual(len(self.s.calls), 2)
        self.cfg.write_text(self.cfg.read_text().replace("base_url: " + self.url + "/v1",
                                                         "base_url: " + self.url + "/other/v1"))
        self.assertFalse(self.invoke("models", "--json")["from_cache"])
        self.assertEqual(self.s.calls[-1][0].path, "/other/v1/models")

    def test_ping(self):
        self.check_case("ping")

    def test_config(self):
        self.assertEqual(self.invoke("config", "path").strip(), str(self.cfg))
        self.invoke("config", "list")
        self.invoke("config", "set", "default_model", "new")
        self.assertEqual(self.cfg.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.invoke("config", "get", "default_model").strip(), "new")
        self.assertEqual(self.invoke("ask", "--dry-run", "-m", "panel", "x")["chain"], MODELS)
        self.assertEqual(self.invoke("draw", "--dry-run", "x")["model"], "illustrator")
        self.assertEqual(self.invoke("decide", "--dry-run", "--noul", "x=y", "x")["model"], "decider")

    def test_editor(self):
        editor = self.home / "my editor"
        editor.write_text('#!/bin/sh\nprintf "%s" "$1" > edited\n')
        editor.chmod(0o700)
        self.invoke("config", "edit", extra={"VISUAL": f'"{editor}"'})
        self.assertEqual((self.home / "edited").read_text(), str(self.cfg))

    def test_cache_refresh_failure(self):
        self.assertFalse(self.invoke("models", "--json")["from_cache"])
        self.assertTrue(self.invoke("models", "--json")["from_cache"])
        self.s.fail = True
        self.assertTrue(self.invoke("models", "--json", "--refresh")["from_cache"])
        self.assertEqual(len(self.s.calls), 2)

    def test_init(self):
        self.invoke("init", "--force", "--base-url", self.url, "--default-model", "panel",
                    stdin=KEY + "\nn\nn\nn\n")
        self.assertEqual(self.cfg.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.invoke("ask", "--dry-run", "x")["chain"], MODELS)
        self.assertEqual(self.invoke("draw", "--dry-run", "x")["model"], "illustrator")
        self.assertFalse(self.s.calls)

    def test_update_bad_dir(self):
        self.invoke("update", "--check", "--skill-dir", str(self.home), code=1)
        self.assertFalse(self.s.calls)

    def test_reject(self):
        for args in [("ask", "--extra-body", '{"model":"bad"}'),
                     ("compare", "-m", "one"), ("council", "-m", "panel", "--rounds", "21"),
                     ("draw", "--extra-headers", '{"Authorization":"x"}'),
                     ("decide", "--noul", "z=x", "--extra-body", '{"state":"x"}')]:
            with self.subTest(args=args):
                obj = self.invoke(*args, "--json", "p", code=1)
                self.assertEqual(obj["error"]["code"], 1)
        self.assertFalse(self.s.calls)


if __name__ == "__main__":
    CANDIDATE = str(Path(sys.argv[1]).resolve(strict=True))
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
