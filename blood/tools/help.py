"""用本地 Go 对照版生成双语帮助快照。Blood 编译、运行时均不调用 Go。"""
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
COMMANDS = ["", "ask", "compare", "council", "decide", "draw", "models", "ping",
            "update", "init", "config", "config get", "config path", "config set",
            "config list", "config edit"]


def literal(s):
    return json.dumps(s, ensure_ascii=False).replace("$", "$$")


def generate():
    yield "namespace brain\n"
    yield "// 由 tools/help.py 从 Go CLI 的中英帮助生成。"
    yield "pub fn cli_help(topic: str, zh: bool) -> Option<str> {"
    with tempfile.TemporaryDirectory() as home:
        for topic in COMMANDS:
            yield f"    if topic == {literal(topic)} {{"
            for lang in ("zh", "en"):
                msg = subprocess.check_output(
                    [ROOT / "bin/brain-go", *topic.split(), "--help"], text=True,
                    cwd=home, env={"HOME": home, "BRAIN_LANG": lang})
                if lang == "zh":
                    yield f"        if zh {{ return .Some({literal(msg)}) }}"
                else:
                    yield f"        return .Some({literal(msg)})"
            yield "    }"
    yield "    .None"
    yield "}"


if __name__ == "__main__":
    (ROOT / "src/help.blood").write_text("\n".join(generate()) + "\n")
