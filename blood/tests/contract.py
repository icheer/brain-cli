"""用回环假网关校验聊天协议。无需用户配置、凭据或第三方包。"""
import json
import os
import selectors
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HERE = Path(__file__).resolve().parent
CASES = [json.loads(line) for line in (HERE / "framing.jsonl").read_text().splitlines()]
PROMPT = '中文 "quoted"\nline\\two'
MODEL = "vendor/test"
KEY = "test-only-81a4"
HELLO = 'data: {"choices":[{"delta":{"content":"hello"}}]}\n\n'
FINISH = 'data: {"choices":[{"delta":{},"finish_reason":"stop"}]}\n\n'
DONE = "data: [DONE]\n\n"


class Gateway(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_POST(self):
        s = self.server
        release, status, parts = s.release, s.status, s.parts
        n = int(self.headers.get("Content-Length", "0"))
        s.requests.append((self.path, self.headers, self.rfile.read(n)))
        if s.delay_headers:
            release.wait(3)
        try:
            self.send_response(status)
            self.send_header("Connection", "close")
            if hasattr(s, "location"):
                self.send_header("Location", s.location)
            self.send_header("Content-Type", "text/event-stream" if status == 200 else "application/json")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for part in parts:
                if part is None:
                    if not release.wait(3):
                        return
                    continue
                data = part.encode()
                # 刻意拆开字段、UTF-8 字符和 JSON 边界。
                for pos in range(0, len(data), 7):
                    piece = data[pos:pos + 7]
                    self.wfile.write(b"%x\r\n" % len(piece) + piece + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        except (BrokenPipeError, ConnectionResetError):
            pass  # 读到 [DONE]、HTTP 错误或超时后客户端可主动关闭。


class Contract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        s = cls.server = ThreadingHTTPServer(("127.0.0.1", 0), Gateway)
        threading.Thread(target=s.serve_forever, daemon=True).start()
        cls.addClassCleanup(s.server_close)
        cls.addClassCleanup(s.shutdown)
        cls.url = f"http://127.0.0.1:{s.server_port}"

    def invoke(self, *flags, parts=(HELLO + FINISH + DONE,), status=200,
               code=0, count=1, base="", gate=False, delay=False, key=KEY, kind=None, upstream=None):
        s = self.server
        s.requests, s.parts, s.status = [], parts, status
        s.release, s.delay_headers = threading.Event(), delay
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "config.yaml"
            cfg.touch(mode=0o600)
            cfg.write_text("retry_max: 0\n")
            env = dict(HOME=tmp, BRAIN_CONFIG=str(cfg), BRAIN_LANG="en",
                       BRAIN_API_KEY=key, BRAIN_BASE_URL=self.url + base,
                       BRAIN_DEFAULT_MODEL=MODEL)
            with subprocess.Popen([CANDIDATE, "ask", *flags, PROMPT], env=env, cwd=tmp,
                                  stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE) as proc:
                prefix = b""
                try:
                    if gate:
                        # 客户端未交付第一段之前，服务端绝不发下一段或 EOF。
                        with selectors.DefaultSelector() as sel:
                            sel.register(proc.stdout, selectors.EVENT_READ)
                            self.assertTrue(sel.select(2), "首段被缓冲")
                            prefix = os.read(proc.stdout.fileno(), 32)
                            self.assertEqual(prefix, b"hello")
                        s.release.set()
                    out, err = proc.communicate(timeout=6)
                finally:
                    s.release.set()
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait()
        out = (prefix + out).decode()
        self.assertNotIn(KEY, out + err.decode())
        self.assertEqual(proc.returncode, code, (out, err))
        self.assertEqual(len(s.requests), count)
        if count:
            path, h, req = s.requests[0]
            self.assertEqual(path, "/v1/chat/completions")
            self.assertEqual(h.get("Authorization"), "Bearer " + KEY)
            self.assertEqual(h.get_content_type(), "application/json")
            self.assertEqual(h.get("Accept"), "text/event-stream")
            model = flags[flags.index("-m") + 1] if "-m" in flags else MODEL
            self.assertEqual(json.loads(req), {
                "model": model, "stream": True, "stream_options": {"include_usage": True},
                "messages": [{"role": "user", "content": [{"type": "text", "text": PROMPT}]}]})
        if "--json" not in flags and "--dry-run" not in flags:
            return out
        self.assertTrue(out.endswith("\n") and out.count("\n") == 1, out)
        obj = json.loads(out)
        if "--json" in flags:
            ms = obj.pop("latency_ms", 0) if code == 1 else obj.pop("latency_ms")
            self.assertIs(type(ms), int)
            self.assertGreaterEqual(ms, 0)
            if code:
                self.assertEqual(obj["error"]["code"], code)
                self.assertTrue(obj["error"].pop("message").strip())
                self.assertTrue(err.strip())
                if code == 1 and ("--stream" in flags or "--dry-run" in flags):
                    self.assertEqual(obj, {"error": {"code": 1, "type": "usage", "retryable": False}})
                    return obj
                if kind is None:
                    kind = {1: "usage", 4: "timeout", 7: "config_missing"}[code]
                error = {"type": kind, "code": code, "retryable": kind in
                         {"timeout", "rate_limited", "upstream", "incomplete"}}
                if count:
                    error["attempted_models"] = [MODEL]
                if status != 200 or upstream is not None:
                    error["upstream_status"] = upstream if upstream is not None else status
                self.assertEqual(obj, {"error": error, "model": "", "requested_model": MODEL if count else "",
                                       "usage": None, "content": "", "finish_reason": ""})
            else:
                self.assertIsNone(obj["error"])
                self.assertEqual((obj["model"], obj["requested_model"]), (MODEL, MODEL))
        return obj

    def test_framing(self):
        for label, body, usage in CASES:
            with self.subTest(label=label):
                obj = self.invoke("--json", parts=(body,))
                self.assertEqual((obj["content"], obj["finish_reason"]), ("hello", "stop"))
                self.assertEqual(obj["usage"], {"prompt_tokens": 3, "completion_tokens": 2,
                                                "total_tokens": 5} if usage else None)

    def test_incremental(self):
        out = self.invoke("--stream", parts=(HELLO, None, FINISH + DONE), gate=True)
        self.assertEqual(out, "hello\n")

    def test_partial(self):
        self.assertEqual(self.invoke(parts=(HELLO + DONE,), code=5), "")
        self.assertEqual(self.invoke("--stream", parts=(HELLO + DONE,), code=5), "hello")
        self.invoke("--json", parts=(HELLO + DONE,), code=5, kind="incomplete")
        usage = 'data: {"choices":[],"usage":{"total_tokens":8}}\n\n'
        self.invoke("--json", parts=(HELLO + usage + DONE,), code=5, kind="incomplete")

    def test_nested(self):
        body = ('data: {\ndata: "metadata":\ndata: {"usage":{"total_tokens":99}}\n'
                'data: , "choices":[{"delta":{},"finish_reason":"stop"}]}\n\n')
        self.assertIsNone(self.invoke("--json", parts=(HELLO + body + DONE,))["usage"])

    def test_wire(self):
        self.assertEqual(self.invoke("--dry-run", "-m", "other", count=0), {
            "requested_model": "other", "chain": ["other"], "text_bytes": len(PROMPT.encode()),
            "messages": [{"role": "user", "content": [{"type": "text", "text": PROMPT}]}]})
        self.assertEqual(self.invoke("-m", "other", base="/v1/"), "hello\n")
        body = 'data: {"choices":[{"delta":{"reasoning_content":"想","content":"好"}}]}\n\n'
        obj = self.invoke("--json", parts=(body + FINISH,), base="/v1")
        self.assertEqual((obj["content"], obj["thinking"]), ("好", "想"))

    def test_errors(self):
        for status, code, kind in [(401, 2, "auth"), (403, 2, "auth"), (429, 3, "rate_limited"),
                                   (404, 5, "model_not_found"), (500, 5, "upstream")]:
            with self.subTest(status=status):
                self.invoke("--json", status=status, code=code, kind=kind, parts=('{"error":"bad"}',))
        self.invoke("--json", kind="upstream", upstream=500,
                    parts=('data: {"error":{"message":"bad","code":500}}\n\n',), code=5)

    def test_timeout(self):
        self.invoke("--json", "--timeout", "1", delay=True, code=4)
        self.invoke("--json", "--timeout", "1", parts=(HELLO, None, FINISH), code=4)

    @unittest.skipUnless(Path("/dev/full").is_char_device(), "需要 /dev/full")
    def test_output_delivery(self):
        with tempfile.TemporaryDirectory() as tmp, open("/dev/full", "wb") as full:
            env = dict(HOME=tmp, BRAIN_BASE_URL=self.url, BRAIN_API_KEY=KEY,
                       BRAIN_DEFAULT_MODEL=MODEL, BRAIN_CONFIG=tmp + "/config.yaml")
            p = subprocess.run([CANDIDATE, "ask", "--dry-run", PROMPT], cwd=tmp,
                               stdin=subprocess.DEVNULL, stdout=full, stderr=subprocess.PIPE,
                               env=env, timeout=5)
            self.assertEqual(p.returncode, 1)
            self.assertIn(b"stdout", p.stderr)
            self.assertNotIn(KEY.encode(), p.stderr)

    def test_validation(self):
        for flags in [("--timeout", "-1"), ("--timeout", "86401"), ("--stream",), ("--dry-run",)]:
            with self.subTest(flags=flags):
                self.invoke("--json", *flags, code=1, count=0)
        self.invoke("--json", key="", code=7, count=0)
        self.invoke("--unsupported", code=1, count=0)


if __name__ == "__main__":
    CANDIDATE = str(Path(sys.argv[1]).resolve(strict=True))
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
