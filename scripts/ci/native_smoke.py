#!/usr/bin/env python3
"""跨平台原生 smoke 测试（Linux amd64/arm64、macOS intel/arm64、Windows x64/arm64）。

纯 Python 3 标准库实现，零第三方依赖、不使用任何真实凭据：
- 可选校验 Release 归档的 SHA256SUMS 并安全解压提取可执行文件；
- 可选校验宿主 OS / 架构与目标矩阵一致；
- 在纯隔离临时目录与干净环境变量中运行本地 127.0.0.1 假网关，依次验证：
  1. 可执行与 --version（含可选版本匹配）
  2. ask --dry-run（零网络请求、单行 JSON 形状）
  3. ask SSE 默认模式（HTTP/1.1 分块传输跨 UTF-8 字节边界、鉴权头/请求体核对）
  4. ask --stream SSE 流式模式
  5. ask --json SSE 信封模式（content / finish_reason / usage / latency_ms / error）
  6. ask --json 401 鉴权失败路径（退出码 2、错误信封、零密钥泄露）
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import platform
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

DUMMY_KEY = "smoke-test-dummy-key-do-not-use"
DEFAULT_MODEL = "vendor/smoke-default"
OVERRIDE_MODEL = "vendor/smoke-override"
EXPECTED_TEXT = "hello 世界"

SSE_FRAMES = (
    'data: {"choices":[{"delta":{"content":"hello "}}]}\n\n'
    'data: {"choices":[{"delta":{"content":"世界"}}]}\n\n'
    'data: {"choices":[{"delta":{},"finish_reason":"stop"}],'
    '"usage":{"prompt_tokens":2,"completion_tokens":3,"total_tokens":5}}\n\n'
    "data: [DONE]\n\n"
)


def normalize_os(raw: str) -> str:
    low = raw.lower()
    if low.startswith("linux"):
        return "linux"
    if low == "darwin":
        return "darwin"
    if low.startswith("win") or low in {"cygwin", "msys"}:
        return "windows"
    return low


def normalize_arch(raw: str) -> str:
    low = raw.lower()
    if low in {"x86_64", "amd64"}:
        return "amd64"
    if low in {"aarch64", "arm64"}:
        return "arm64"
    return low


def verify_sha256(archive: Path, checksums_file: Path) -> str:
    """严格核对归档文件与 SHA256SUMS 中的记录。"""
    target_name = archive.name
    expected_hashes: list[str] = []
    line_re = re.compile(r"^([0-9a-fA-F]{64})\s+\*?(.+)$")

    for raw_line in checksums_file.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m = line_re.match(line)
        if not m:
            raise AssertionError(f"malformed line in {checksums_file.name}: {line!r}")
        digest, fname = m.group(1).lower(), m.group(2).strip()
        if fname.startswith("./"):
            fname = fname[2:]
        if fname == target_name:
            expected_hashes.append(digest)

    if len(expected_hashes) != 1:
        raise AssertionError(
            f"expected exactly 1 checksum entry for {target_name} in {checksums_file.name}, "
            f"found {len(expected_hashes)}"
        )

    h = hashlib.sha256()
    with archive.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    actual = h.hexdigest().lower()
    expected = expected_hashes[0]

    if not hmac.compare_digest(actual, expected):
        raise AssertionError(
            f"SHA-256 mismatch for {target_name}:\n"
            f"  expected: {expected}\n"
            f"  actual:   {actual}"
        )
    print(f"[ok] SHA-256 verified for {target_name}: {actual}")
    return actual


def safe_extract_archive(archive: Path, dest_dir: Path) -> Path:
    """安全解压 tar.gz 并定位当前平台对应的 brain 可执行文件。"""
    dest_root = dest_dir.resolve()
    with tarfile.open(archive, "r:gz") as tf:
        members = tf.getmembers()
        if not members:
            raise AssertionError(f"archive {archive.name} is empty")
        for member in members:
            name = member.name
            if not name or name.startswith(("/", "\\")) or re.match(r"^[A-Za-z]:", name):
                raise AssertionError(f"refusing unsafe absolute tar member: {name!r}")
            parts = Path(name).parts
            if ".." in parts:
                raise AssertionError(f"refusing unsafe parent traversal tar member: {name!r}")
            if not (member.isfile() or member.isdir()):
                raise AssertionError(
                    f"refusing unsupported tar member type ({member.type!r}): {name!r}"
                )
            resolved = (dest_root / name).resolve()
            if resolved != dest_root and dest_root not in resolved.parents:
                raise AssertionError(f"tar member escapes destination: {name!r}")

        if sys.version_info >= (3, 12):
            tf.extractall(path=dest_root, members=members, filter="data")
        else:
            tf.extractall(path=dest_root, members=members)

    exe_name = "brain.exe" if os.name == "nt" else "brain"
    candidate = dest_root / exe_name
    if not candidate.is_file():
        raise AssertionError(f"expected executable {exe_name!r} not found in {archive.name}")

    if os.name != "nt":
        mode = candidate.stat().st_mode
        candidate.chmod(mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    print(f"[ok] Extracted binary: {candidate} ({candidate.stat().st_size} bytes)")
    return candidate


class SmokeGatewayHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: object) -> None:  # noqa: A002
        return

    def do_POST(self) -> None:
        server: SmokeGatewayServer = self.server  # type: ignore[assignment]
        length = int(self.headers.get("Content-Length", "0"))
        raw_body = self.rfile.read(length)
        with server.lock:
            server.requests.append((self.path, dict(self.headers.items()), raw_body))
            status = server.status
            body_bytes = server.body_bytes
            chunked = server.chunked
            content_type = server.content_type

        try:
            self.send_response(status)
            self.send_header("Connection", "close")
            self.send_header("Content-Type", content_type)
            if chunked:
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                # 刻意按 7 字节分块发送，覆盖跨 UTF-8 字节与 SSE 帧边界。
                for pos in range(0, len(body_bytes), 7):
                    piece = body_bytes[pos : pos + 7]
                    self.wfile.write(f"{len(piece):x}\r\n".encode("ascii") + piece + b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
            else:
                self.send_header("Content-Length", str(len(body_bytes)))
                self.end_headers()
                self.wfile.write(body_bytes)
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass


class SmokeGatewayServer(ThreadingHTTPServer):
    allow_reuse_address = True

    def __init__(self) -> None:
        super().__init__(("127.0.0.1", 0), SmokeGatewayHandler)
        self.lock = threading.Lock()
        self.requests: list[tuple[str, dict[str, str], bytes]] = []
        self.status: int = 200
        self.content_type: str = "text/event-stream"
        self.body_bytes: bytes = SSE_FRAMES.encode("utf-8")
        self.chunked: bool = True

    def configure(
        self,
        *,
        status: int = 200,
        content_type: str = "text/event-stream",
        body_text: str = SSE_FRAMES,
        chunked: bool = True,
    ) -> None:
        with self.lock:
            self.requests.clear()
            self.status = status
            self.content_type = content_type
            self.body_bytes = body_text.encode("utf-8")
            self.chunked = chunked

    def snapshot_requests(self) -> list[tuple[str, dict[str, str], bytes]]:
        with self.lock:
            return list(self.requests)


def build_isolated_env(work_dir: Path, cfg_path: Path, base_url: str) -> dict[str, str]:
    """构造完全隔离的最小环境：不继承代理、真实凭据或宿主用户目录。"""
    sub_tmp = work_dir / "tmp"
    sub_tmp.mkdir(parents=True, exist_ok=True)

    env: dict[str, str] = {}
    if os.name == "nt":
        for key in (
            "PATH",
            "SYSTEMROOT",
            "WINDIR",
            "COMSPEC",
            "PATHEXT",
            "SYSTEMDRIVE",
            "OS",
            "PROCESSOR_ARCHITECTURE",
            "NUMBER_OF_PROCESSORS",
        ):
            val = os.environ.get(key)
            if val is not None:
                env[key] = val
        appdata = work_dir / "appdata"
        localappdata = work_dir / "localappdata"
        appdata.mkdir(parents=True, exist_ok=True)
        localappdata.mkdir(parents=True, exist_ok=True)
        env["HOME"] = str(work_dir)
        env["USERPROFILE"] = str(work_dir)
        env["APPDATA"] = str(appdata)
        env["LOCALAPPDATA"] = str(localappdata)
        env["TEMP"] = str(sub_tmp)
        env["TMP"] = str(sub_tmp)
    else:
        env["PATH"] = os.environ.get("PATH", "/usr/bin:/bin")
        xdg_cfg = work_dir / "xdg-config"
        xdg_cache = work_dir / "xdg-cache"
        xdg_cfg.mkdir(parents=True, exist_ok=True)
        xdg_cache.mkdir(parents=True, exist_ok=True)
        env["HOME"] = str(work_dir)
        env["XDG_CONFIG_HOME"] = str(xdg_cfg)
        env["XDG_CACHE_HOME"] = str(xdg_cache)
        env["TMPDIR"] = str(sub_tmp)

    env["NO_PROXY"] = "127.0.0.1,localhost,::1"
    env["no_proxy"] = "127.0.0.1,localhost,::1"
    env["BRAIN_CONFIG"] = str(cfg_path)
    env["BRAIN_LANG"] = "en"
    env["BRAIN_BASE_URL"] = base_url
    env["BRAIN_API_KEY"] = DUMMY_KEY
    env["BRAIN_DEFAULT_MODEL"] = DEFAULT_MODEL
    return env


def run_cli(
    binary: Path,
    args: list[str],
    *,
    env: dict[str, str],
    cwd: Path,
    timeout: int = 20,
) -> tuple[int, str, str]:
    proc = subprocess.run(
        [str(binary), *args],
        cwd=str(cwd),
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )
    out = proc.stdout.decode("utf-8", errors="strict")
    err = proc.stderr.decode("utf-8", errors="strict")
    if DUMMY_KEY in out or DUMMY_KEY in err:
        raise AssertionError(f"dummy API key leaked in output for args={args!r}")
    return proc.returncode, out, err


def assert_chat_request(
    requests: list[tuple[str, dict[str, str], bytes]],
    *,
    expected_model: str,
    expected_prompt: str,
) -> None:
    if len(requests) != 1:
        raise AssertionError(f"expected 1 HTTP request, got {len(requests)}")
    path, headers, raw_body = requests[0]
    if path != "/v1/chat/completions":
        raise AssertionError(f"unexpected request path: {path!r}")
    lower_headers = {k.lower(): v for k, v in headers.items()}
    if lower_headers.get("authorization") != f"Bearer {DUMMY_KEY}":
        raise AssertionError("missing or mismatched Authorization header")
    if "application/json" not in lower_headers.get("content-type", "").lower():
        raise AssertionError(f"unexpected Content-Type: {lower_headers.get('content-type')!r}")
    if "text/event-stream" not in lower_headers.get("accept", "").lower():
        raise AssertionError(f"unexpected Accept header: {lower_headers.get('accept')!r}")

    payload = json.loads(raw_body.decode("utf-8"))
    if payload.get("model") != expected_model:
        raise AssertionError(f"expected model {expected_model!r}, got {payload.get('model')!r}")
    if payload.get("stream") is not True:
        raise AssertionError(f"expected stream=true, got {payload.get('stream')!r}")
    messages = payload.get("messages")
    if not isinstance(messages, list) or not messages:
        raise AssertionError(f"unexpected messages payload: {payload!r}")
    if expected_prompt not in json.dumps(messages, ensure_ascii=False):
        raise AssertionError(f"prompt {expected_prompt!r} missing from request messages")


def run_smoke_suite(binary: Path, expect_version: str | None) -> None:
    server = SmokeGatewayServer()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        base_url = f"http://127.0.0.1:{server.server_port}"
        with tempfile.TemporaryDirectory(prefix="brain-native-smoke-") as tmp_str:
            work_dir = Path(tmp_str)
            cfg_path = work_dir / "config.yaml"
            cfg_path.write_text("retry_max: 0\n", encoding="utf-8")
            if os.name != "nt":
                os.chmod(cfg_path, 0o600)

            env = build_isolated_env(work_dir, cfg_path, base_url)

            # 1. 可执行与 --version
            server.configure()
            rc, out, err = run_cli(binary, ["--version"], env=env, cwd=work_dir)
            if rc != 0:
                raise AssertionError(f"--version failed (rc={rc}): stdout={out!r} stderr={err!r}")
            ver_line = out.strip()
            if "brain" not in ver_line.lower():
                raise AssertionError(f"unexpected --version output: {ver_line!r}")
            if expect_version:
                want = expect_version.lstrip("v")
                if not re.search(rf"(?<![0-9A-Za-z.]){re.escape(want)}(?![0-9A-Za-z.])", ver_line):
                    raise AssertionError(
                        f"--version output {ver_line!r} does not contain expected version {want!r}"
                    )
            if server.snapshot_requests():
                raise AssertionError("--version unexpectedly issued network requests")
            print(f"[ok] version: {ver_line}")

            # 2. ask --dry-run（零网络）
            server.configure()
            rc, out, err = run_cli(
                binary,
                ["ask", "--dry-run", "-m", OVERRIDE_MODEL, "hello dry-run"],
                env=env,
                cwd=work_dir,
            )
            if rc != 0:
                raise AssertionError(f"ask --dry-run failed (rc={rc}): stdout={out!r} stderr={err!r}")
            if server.snapshot_requests():
                raise AssertionError("ask --dry-run unexpectedly issued network requests")
            norm_out = out.replace("\r\n", "\n")
            if not norm_out.endswith("\n") or norm_out.count("\n") != 1:
                raise AssertionError(f"ask --dry-run did not output single-line JSON: {out!r}")
            dry_obj = json.loads(norm_out)
            if dry_obj.get("requested_model") != OVERRIDE_MODEL:
                raise AssertionError(f"unexpected dry-run requested_model: {dry_obj!r}")
            if dry_obj.get("chain") != [OVERRIDE_MODEL]:
                raise AssertionError(f"unexpected dry-run chain: {dry_obj!r}")
            if "hello dry-run" not in json.dumps(dry_obj.get("messages"), ensure_ascii=False):
                raise AssertionError(f"dry-run missing prompt: {dry_obj!r}")
            print("[ok] ask --dry-run (zero network, valid JSON shape)")

            # 3. ask SSE（默认缓冲模式，7B 分块跨 UTF-8 边界）
            server.configure(status=200, content_type="text/event-stream", body_text=SSE_FRAMES, chunked=True)
            rc, out, err = run_cli(binary, ["ask", "-q", "ping native sse"], env=env, cwd=work_dir)
            if rc != 0:
                raise AssertionError(f"ask SSE failed (rc={rc}): stdout={out!r} stderr={err!r}")
            assert_chat_request(
                server.snapshot_requests(),
                expected_model=DEFAULT_MODEL,
                expected_prompt="ping native sse",
            )
            if out.replace("\r\n", "\n") != f"{EXPECTED_TEXT}\n":
                raise AssertionError(f"unexpected ask SSE stdout: {out!r}")
            print("[ok] ask SSE (default mode, chunked UTF-8)")

            # 4. ask --stream SSE
            server.configure(status=200, content_type="text/event-stream", body_text=SSE_FRAMES, chunked=True)
            rc, out, err = run_cli(
                binary, ["ask", "--stream", "-q", "ping stream sse"], env=env, cwd=work_dir
            )
            if rc != 0:
                raise AssertionError(f"ask --stream failed (rc={rc}): stdout={out!r} stderr={err!r}")
            assert_chat_request(
                server.snapshot_requests(),
                expected_model=DEFAULT_MODEL,
                expected_prompt="ping stream sse",
            )
            if out.replace("\r\n", "\n") != f"{EXPECTED_TEXT}\n":
                raise AssertionError(f"unexpected ask --stream stdout: {out!r}")
            print("[ok] ask --stream SSE")

            # 5. ask --json SSE
            server.configure(status=200, content_type="text/event-stream", body_text=SSE_FRAMES, chunked=True)
            rc, out, err = run_cli(
                binary, ["ask", "--json", "-q", "ping json sse"], env=env, cwd=work_dir
            )
            if rc != 0:
                raise AssertionError(f"ask --json failed (rc={rc}): stdout={out!r} stderr={err!r}")
            assert_chat_request(
                server.snapshot_requests(),
                expected_model=DEFAULT_MODEL,
                expected_prompt="ping json sse",
            )
            norm_out = out.replace("\r\n", "\n")
            if not norm_out.endswith("\n") or norm_out.count("\n") != 1:
                raise AssertionError(f"ask --json did not output single-line JSON: {out!r}")
            json_obj = json.loads(norm_out)
            if json_obj.get("content") != EXPECTED_TEXT:
                raise AssertionError(f"unexpected --json content: {json_obj!r}")
            if json_obj.get("finish_reason") != "stop":
                raise AssertionError(f"unexpected --json finish_reason: {json_obj!r}")
            if json_obj.get("error") is not None:
                raise AssertionError(f"unexpected --json error: {json_obj!r}")
            usage = json_obj.get("usage")
            if not isinstance(usage, dict) or usage.get("total_tokens") != 5:
                raise AssertionError(f"unexpected --json usage: {json_obj!r}")
            latency = json_obj.get("latency_ms")
            if type(latency) is not int or latency < 0:
                raise AssertionError(f"unexpected --json latency_ms: {json_obj!r}")
            print("[ok] ask --json SSE (content + finish_reason + usage + latency_ms)")

            # 6. 401 鉴权失败路径（退出码 2、无密钥泄露）
            server.configure(
                status=401,
                content_type="application/json",
                body_text='{"error":{"message":"dummy unauthorized"}}',
                chunked=False,
            )
            rc, out, err = run_cli(
                binary, ["ask", "--json", "-q", "ping auth error"], env=env, cwd=work_dir
            )
            if rc != 2:
                raise AssertionError(f"expected exit code 2 for 401, got {rc}: out={out!r} err={err!r}")
            assert_chat_request(
                server.snapshot_requests(),
                expected_model=DEFAULT_MODEL,
                expected_prompt="ping auth error",
            )
            err_obj = json.loads(out.replace("\r\n", "\n"))
            if not isinstance(err_obj.get("error"), dict) or err_obj["error"].get("code") != 2:
                raise AssertionError(f"unexpected 401 JSON envelope: {err_obj!r}")
            if not str(err_obj["error"].get("message", "")).strip() or not err.strip():
                raise AssertionError(f"expected non-empty error message and stderr: {err_obj!r} {err!r}")
            print("[ok] ask --json 401 error classification (exit 2, no secret leak)")
    finally:
        server.shutdown()
        server.server_close()


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Native isolated smoke test for brain CLI.")
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--binary", type=Path, help="Path to an existing brain executable to test.")
    src.add_argument("--archive", type=Path, help="Path to a release .tar.gz archive to verify & test.")
    parser.add_argument(
        "--checksums",
        type=Path,
        help="Path to SHA256SUMS file (required when --archive is used).",
    )
    parser.add_argument(
        "--expect-version",
        default=None,
        help="Optional expected version string in --version output (leading v ignored).",
    )
    parser.add_argument(
        "--expect-os",
        choices=("linux", "darwin", "windows"),
        default=None,
        help="Optional host OS assertion.",
    )
    parser.add_argument(
        "--expect-arch",
        choices=("amd64", "arm64"),
        default=None,
        help="Optional host architecture assertion.",
    )
    args = parser.parse_args()
    if args.archive and not args.checksums:
        parser.error("--checksums is required when --archive is provided")
    return args


def main() -> int:
    args = parse_args()

    host_os = normalize_os(sys.platform)
    host_arch = normalize_arch(platform.machine())
    print(f"Host environment: os={host_os} arch={host_arch} python={platform.python_version()}")

    if args.expect_os and host_os != args.expect_os:
        raise AssertionError(f"host OS mismatch: expected {args.expect_os}, got {host_os}")
    if args.expect_arch and host_arch != args.expect_arch:
        raise AssertionError(f"host arch mismatch: expected {args.expect_arch}, got {host_arch}")

    extract_tmp: Path | None = None
    try:
        if args.archive:
            archive_path = args.archive.resolve(strict=True)
            checksums_path = args.checksums.resolve(strict=True)
            verify_sha256(archive_path, checksums_path)
            extract_tmp = Path(tempfile.mkdtemp(prefix="brain-extract-"))
            binary_path = safe_extract_archive(archive_path, extract_tmp)
        else:
            binary_path = args.binary.resolve(strict=True)
            if not binary_path.is_file():
                raise AssertionError(f"binary not found: {binary_path}")

        run_smoke_suite(binary_path, args.expect_version)
        print("ALL NATIVE SMOKE CHECKS PASSED")
        return 0
    finally:
        if extract_tmp is not None:
            shutil.rmtree(extract_tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
