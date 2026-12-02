# brain-cli

**English** | [简体中文](README.zh-CN.md)

<p align="center">
  <img src="banner.jpg" alt="brain — side-brain CLI for AI agents, with ask, compare, council, decide, and draw">
</p>

> The repo is named `brain-cli`; the binary command is **`brain`**.

`brain` is a minimalist CLI that acts as a "side brain" for host agents (Claude Code, Codex, DeepSeek Harness, etc.): it calls an LLM gateway via the OpenAI Chat Completions compatible protocol, performs one high-quality advisory/analysis call, and hands the result back to the agent cleanly. The same model reviewing its own conclusions cannot catch its own systematic bias — brain plugs in heterogeneous cross-vendor models as an independent second opinion.

## Highlights

- **Agent-friendly**: stdout carries only the model reply; metadata/warnings/heartbeat all go to stderr. Pipes / `-f` multi-file / `-i` image multimodal input work out of the box; multi-source inputs are wrapped in XML-style tags (`<user_message>`/`<attachment>`/`<stdin>`) for unambiguous context separation
- **Model alias routing**: `fast` / `reason` / `coding` / `vision` aliases plus automatic failover (retry with backoff, switch along the chain, noted on stderr) — agents never memorize model names
- **Parallel cross-examination**: `brain compare -m a,b -m reason` sends the same question to several models at once; replies concatenated under `===== model: X =====` headers (`--json` gives `responses[]`). In compare, an alias is a model-group shortcut and each leg does no failover; `--blind` prints anonymous Model_A/B to guard the adjudicator against brand bias
- **Serial debate `brain council`**: N models discuss one topic over rounds — round 1 goes out blind-parallel (kills first-speaker anchoring), later rounds are serial with a growing transcript so later speakers critique earlier ones (default order depends on seat count: rotate with 3+ seats, fixed A-B-A-B with 2; `--order rotate|fixed|snake` overrides `--blind` anonymizes seats as `Model_A/B` across prompts and output); the final round states each seat's position, what changed, and unresolved disagreements. Lenses/stances need no syntax: a seat-to-lens table written into the context *is* the protocol. Seats retry same-model only (a mid-council model swap would be identity fraud); absences are marked, and paid-for speeches survive early termination or SIGINT
- **Decisions `brain decide`**: System One typed judgments — ask a set of yes/no, choice, or score questions about a state and get probabilities plus optional confidence (zero prose); stdout is the jq-ready answers JSON directly. Sub-second at roughly 1/200th of chat pricing. Classification and scoring only (reading order, investigation routing, queue triage) — judgments needing reasoning stay with ask/council; protocol is the TypeSafe wire (`/v1/systemone`) de-facto standard only; same-model retries, never cross-model failover (calibration baselines must not drift); images ride the `--extra-body` escape hatch
- **Image generation `brain draw`**: one call, one image, auto-saved. Protocol is inferred from the model name (contains `gemini` → Gemini native, anything else → OpenAI Images; `draw.type` overrides); a separate optional `draw:` config section falls back to your existing base_url/api_key, and `--aspect`/`--res` are unified semantics translated per protocol. `-i` reference images switch to edit mode; `--extra-body` passes protocol-specific params through (grok's `aspect_ratio` etc.; top level on openai, merged into imageConfig on gemini). stdout prints exactly the saved file path; `--json` gives the usual single object. No auto-retry — images are billed per piece
- **Optional reasoning effort & output budget**: `-e low|medium|high|…` and `--max-output-tokens N`, both passed through as-is (unset = model/gateway defaults; tiers are model-specific — e.g. Zhipu GLM-5.3 only has low/high/max)
- **Generic escape hatch `--extra-body` / `--extra-headers`**: any request-body field (temperature, response_format, vendor-specific…) and HTTP header passes through as a top-level JSON assign (inline or `@file`, repeatable and merged in order); reserved keys are rejected to prevent self-sabotage, `--dry-run` shows the merged result; mirrors OpenAI SDK's extra_body/extra_headers
- **Parseable**: exit codes 0-7 / 130 with full semantics; `--json` always emits exactly one object (jq parses unconditionally; `error.code` matches the exit code)
- **Robust transport**: SSE long connection (survives idle-link middleboxes) + in-stream error-event detection (real gateways answer HTTP 200 with a `data:{"error":…}` payload) + 15s stderr heartbeat (local progress display, zero network traffic) + one overall budget (retries eat the same deadline) + truncation detection (content without a `finish_reason` is incomplete — one-api-family relays append `[DONE]` and close cleanly even after an upstream cut; treated as an upstream error with retry/failover, exit 5, `error.type=incomplete`; if your gateway genuinely never sends finish_reason, declare it with `brain config set require_finish_reason false`) — verified item by item against real one-api-family gateway behavior, not textbook HTTP
- **Stateless**: multi-turn context is assembled by the caller
- **Bilingual UI (zh/en)**: chosen automatically via `BRAIN_LANG` > `LC_ALL`/`LC_MESSAGES`/`LANG` (`zh*` → Chinese, anything else set → English) > timezone fallback (UTC+8 → Chinese); override any time with `BRAIN_LANG=zh|en`
- **Cross-platform**: darwin / linux / windows × amd64 / arm64, released via goreleaser, ~9MB static binary

## 30-second start

### One-line install — paste this to your agent

```text
Install the brain skill for me: https://github.com/icheer/brain-cli
```

The agent opens the repo and follows the steps below — this part is written for it:

1. **Place the skill dir**: copy (or symlink) the repo's `skills/brain/` directory into the host's skill directory — Claude Code: `~/.claude/skills/brain` (user-level) or `.claude/skills/brain` inside a project; other hosts usually `.agents/skills/brain`
2. **Install the binary**: run `bash install.sh` inside that directory — downloads the platform binary from Releases into the skill dir (SHA256-verified); append `--link` to also symlink it into `/usr/local/bin` for direct terminal use
3. **Self-check**: run `brain ping`. Without a gateway configured, `ping` fails with fix hints — at that point have the **user run `brain init` (interactive wizard) or `brain config set` by themselves in their own terminal**: the key is typed by the user straight into a local 0600 file and never travels through the agent chat (conversation transcripts may be retained); never type or request plaintext keys on the user's behalf

The binary is ready in the current session; the skill itself takes effect from the next session. Manual steps below.

`brain` is **BYOK** (Bring Your Own Key): it provides no model service itself. You need the address and key of any **OpenAI-compatible API**. **An aggregator gateway such as OpenRouter fits best**: one key reaches models from many vendors, which is what makes the cross-vendor check in `compare` / `council` possible. A single vendor's official API works too, with fewer models to choose from. For example:

| Service | base_url |
| --- | --- |
| OpenRouter (multi-vendor aggregator) | `https://openrouter.ai/api/v1` |
| Requesty (multi-vendor aggregator) | `https://router.requesty.ai/v1` |
| Vercel AI Gateway (multi-vendor aggregator) | `https://ai-gateway.vercel.sh/v1` |
| DeepSeek | `https://api.deepseek.com/v1` |
| Moonshot / Kimi | `https://api.moonshot.cn/v1` (international: `https://api.moonshot.ai/v1`) |
| Zhipu | `https://open.bigmodel.cn/api/paas/v4` (international: `https://api.z.ai/api/paas/v4`) |

```bash
# Install (pick one)
bash skills/brain/install.sh        # skill scenario: download the binary into the skill dir from Releases (SHA256-verified)
                                    #   append --link to also symlink it into /usr/local/bin (re-running upgrades both),
                                    #   or --global to install there only (auto-sudo if not writable)
# Primary upgrade path: just run brain update once installed — it locates the
#             skill dir and delegates to install.sh (SKILL.md/installer sync
#             included; --check reports versions only; exit codes programmable)
# Windows: run the same script in Git Bash (installs brain.exe; global default ~/bin) or WSL
# Re-running install.sh upgrades in place: it auto-detects your install layout (symlink /
# global / skill-dir) and refreshes SKILL.md from the same release tarball (v0.10.3+)
# Uninstall: bash skills/brain/install.sh --uninstall (removes every installed binary
#            and the global link; idempotent; config file and skill docs stay)
# or grab your platform's package from https://github.com/icheer/brain-cli/releases
go install github.com/icheer/brain-cli@latest   # developers

# Configure (once; the key lives only in a local 0600 file, never in any repo)
brain init                                            # interactive wizard, or the three lines below:
brain config set base_url https://openrouter.ai/api/v1   # any OpenAI-compatible service
brain config set api_key sk-xxxx
brain config set default_model gpt-5.6                # optional; see config.example.yaml for a full example

# First question
brain ping
brain ask -m fast "introduce yourself in one sentence"   # -m also accepts literal model IDs; -e low/medium/high… tunes reasoning effort (optional)
```

```bash
# Multi-model cross-checks — adjudication is always yours (brain ships no built-in judge)

# Parallel: same question to N models at once, replies under ===== model: X ===== headers
brain compare -m reason -f report.md "stress-test the reasoning in this report"
brain compare -m reason -f report.md --json "stress-test the reasoning in this report" | jq -r '.responses[] | select(.ok) | .content'

# Serial debate (council): round 1 blind-parallel, then serial rounds with a growing
# transcript — later speakers critique earlier ones; the final round states each seat's
# position, what changed, unresolved disagreements. Total calls = models × rounds.
brain council -m reason -m coding -f design.md "should this design adopt SQLite for storage"

# Lenses/stances are just context: write a seat-to-lens table via -s. Each seat is told its
# own model ID when it speaks, so it claims the table line that names it — that is the
# whole mapping. One hard rule: the table must spell the RESOLVED model IDs (-m panel
# expands to the chain's IDs — the alias never reaches the seats); everything else
# (separator, wording, layout) is free-form.
brain council -m panel -f design.md \
  -s "seat lenses: aihub/gpt-6-astra = security & failure isolation; anti/gemini-3.8-flash = performance & delivery speed" \
  "should this design ship as is"
```

```bash
# Decisions (System One typed judgments; stdout = jq-ready answers JSON)
brain config set decide.model jev-latest                # once; TypeSafe wire /v1/systemone
brain decide --noul "is_urgent=does this convey urgency" "ticket body…"   # yes/no shorthand (repeatable)
brain decide -Q '{"dept":{"type":"choice","criteria":{"billing":"money","technical":"bugs"}}}' "ticket body…"
brain decide --json --noul "q=x?" "state" | jq -r '.answers.q.noul'
# Classification and scoring only (ranking/routing); typed output does not immunize
# against well-typed wrong answers

# Batch classification: one sample per line (ID<TAB>body); the agent writes intent.json after seeing samples
brain decide --dry-run -Q @intent.json "any one ticket body"     # check the request shape at no cost
while IFS=$'\t' read -r id text; do
  printf '%s\t' "$id"
  brain decide -q -Q @intent.json "$text" </dev/null | jq -r '.intent.choice'
done < tickets.tsv
# `</dev/null` is required: the loop's stdin is the file, and brain would read it as piped input into state
```

`intent.json`:

```json
{"intent":{"type":"choice","instructions":"what is this ticket mainly about",
  "criteria":{"billing":"charges, refunds, invoices, pricing questions","bug":"errors or results that do not match expectations","howto":"asking how to operate or configure something"}}}
```
```

**Why decide when ask already exists?** They answer different kinds of questions:

| | `ask` (System 2) | `decide` (System 1) |
|---|---|---|
| Output | prose; format held by prompting | typed answers + probabilities (yes/no, choice, score), zero prose |
| Latency / cost | seconds, full chat price | sub-second, roughly 1/200th of chat pricing |
| Fits | judgments that need reasoning, explanation, trade-offs | classification and scoring that need no reasoning: reading order, investigation routing, queue triage |
| Parsing | host parses free text, which may not match expectations | plain `jq`; parsing cannot fail |

**Why not call a classifier model's API yourself?** For a one-off, you can. `brain decide` removes the part that repeats on every task:

- **The agent writes the questions per task**: no fixed taxonomy up front. After looking at samples the agent writes the `choice` candidates and `criteria` (or adds yes/no questions with `--noul`), checks the request shape with `--dry-run` at no cost, then runs it.
- **state is assembled exactly like ask**: positional args, `-f`, piped stdin all work; multiple sources get XML tags automatically.
- **Config, auth, retries, timeouts, exit codes and the `--json` envelope match the other primitives**: the calling conventions a host agent already has carry over, and no glue code is rewritten.

**The gain is largest on batches.** Take intent classification over a ticket list of about 2,000 lines: one `decide` per ticket is sub-second and near-free; `ask` would mean 2,000 second-scale prose generations plus parsing.

```bash
# tickets.tsv, one ticket per line: ID<TAB>body; the agent writes intent.json after seeing samples
brain decide --dry-run -Q @intent.json "any one ticket body"     # check the request shape at no cost
while IFS=$'\t' read -r id text; do
  printf '%s\t' "$id"
  brain decide -q -Q @intent.json "$text" </dev/null | jq -r '.intent.choice'
done < tickets.tsv
# `</dev/null` is required: the loop's stdin is the file, and brain would read it as piped input into state
# brain does no client-side batching — one call per item, looped by the host (or xargs -P in parallel, within gateway rate limits)
```

`intent.json` (a single question; add yes/no questions with `--noul`):

```json
{"intent":{"type":"choice","instructions":"what is this ticket mainly about",
  "criteria":{"billing":"charges, refunds, invoices, pricing questions","bug":"errors or results that do not match expectations","howto":"asking how to operate or configure something"}}}
```

```bash
# Image generation (auto-saves to cwd; stdout = the saved path)
brain config set draw.model gemini-3.1-flash-image   # once; draw.base_url/api_key optional (fall back to top-level)
brain draw --res 1K "a cute cat wearing a tiny knitted hat, watercolor style"
brain draw -i cat.jpg "change the hat to red"        # reference image -> edit mode
brain draw -m grok-imagine-image-2.0 --extra-body '{"aspect_ratio":"16:9"}' "..."  # protocol-specific params
# --aspect 1:1|16:9|9:16|… and --res 1K|2K|4K translate per protocol; no auto-retry (billed per image)
```

For agents: copy or link `skills/brain/` into `.claude/skills/` (or `.agents/skills/`); SKILL.md teaches the host agent when to call brain, how, and when not to.

## brain vs. host subagents

Host agents ship their own subagent mechanism (e.g. Claude Code's Task tool): same model, tool access, isolated context. brain **complements** it rather than replacing it — the crux is "swap in a different brain" vs. "spawn another copy of yourself":

| Dimension | brain (side-brain CLI) | host subagent |
| --- | --- | --- |
| Model | any external model on the gateway (cross-vendor — a genuinely independent second opinion) | same-source as the host (self-review; systematic bias correlates with the main thread) |
| Context | sees only the prompt you assemble (bring your own material / `-f`) | can read files and run commands to explore the repo (great for wide sweeps) |
| Side effects | zero — text in, text out, no tool privileges | inherits host tools (file I/O, command execution) |
| Contract | exit codes 0-7/130, `--json`, timeouts/budgets — all programmable | returns report text; lifecycle managed by the host |
| Billing | gateway key; per-call usage visible in `--json` | host subscription/API bill; granularity depends on the host |

**Each one's weaknesses**: brain cannot see your conversation or repo (underfed input gets off-target answers), depends on gateway availability, and cross-vendor behavioral differences (effort tiers, defaults) need probing; subagent review is same-source (the same model checking its own conclusions cannot catch systematic bias), and heavy parallelism inflates token spend.

**Rule of thumb**: "have a different vendor's model cross-check this conclusion / break out of a loop" → brain (multi-model cross-examination in one shot: `brain compare`); "same-model parallel repo-scale exploration and summarization" → subagent. They compose: subagents gather material, brain adjudicates across models.

**Swapping brains doesn't stop at swapping models — the endpoint can be a domain agent**: in niches like information gathering, financial research, fact-checking and personal assistance, a growing number of standalone agents expose OpenAI-compatible endpoints with internal tool use of their own. To the caller it is all a black box: send in the relevant context, take back the result — how the remote side reasons and which tools it orchestrates is its business. The "no Function Calling" rule constrains brain itself (as a client it orchestrates no tools), never what sits behind the endpoint. Precisely because the contract is plain text in and out, bare models and full agents alike share the same exit-code / `--json` / alias / heartbeat conventions. One config points at a single base_url; to mix several endpoints, front them with an aggregating gateway (OpenRouter / the one-api family) or point `BRAIN_CONFIG` at another config file.

## FAQ

**What model service does brain need?** Any OpenAI-compatible API endpoint and key: an official API, an aggregating gateway, or a vendor's direct endpoint. brain provides no models of its own, and the key lives only in the local config file. Run `brain init` for the interactive setup, or `brain config set base_url …` and `brain config set api_key …`.

**What goes after `-m`?** A model alias or a literal model ID. Aliases come from the `aliases` section of your local `config.yaml` (created by `brain init`), and one alias can map to a group of models; `brain models` lists the IDs your gateway offers. A name that was never configured is sent as a literal ID and usually returns 404.

**What is the difference between compare and council?** compare is parallel, council is serial:

| | `compare` | `council` |
|---|---|---|
| Shape | each model answers the same question on its own, unseen by the others | a blind first round, then turns; later speakers see what was said before |
| What you get | several independent answers to line up yourself | a converged conclusion after the models critique and correct each other; the final round states each position and the open disagreements |
| Calls | models | models × rounds |
| Fits | a quick check that different vendors reach the same conclusion | when answers talk past each other and only clash will expose the disagreement |

Start with compare; move to council when the answers clearly diverge or the question deserves the depth.

**Why does the same alias behave differently in ask / compare / council?** In `ask` an alias is a fallback chain: only the first model on it is used, and the next one steps in after a failure. In `compare` and `council` an alias is a model-group shortcut: it expands to the whole group, each model takes a seat, and there is no cross-model failover, because silently swapping a model would blur who said what. Same-model retries apply in all three.

**Why doesn't brain adjudicate for me?** A built-in judge is one more model drawing conclusions for you, and then one more output to trust. brain returns the raw replies and leaves the conclusion to you or your host agent. `compare --blind` and `council --blind` replace model names with Model_A/B so the verdict is not swayed by a familiar brand.

**brain cannot see my conversation or repo. How do I give it material?** Attach files with `-f`, pipe content in, or put it in the question itself. Keep requests and new instructions in the prompt body or `-s`, not in `-f`: attachments are declared as reference data, so instructions inside them are treated as data. `--dry-run` makes no request and shows exactly what would be sent.

**How do I tell whether a call succeeded?** Go by the exit code and the `--json` fields, not by stderr text (it switches between Chinese and English with the environment):

| Exit code | Meaning | Action |
|---|---|---|
| 0 | success | — |
| 1 | usage error; or the result was produced but writing it to stdout failed (output not delivered) | fix the arguments; on a write failure check disk space or the redirect target — this output is not a valid result |
| 2 | auth failure | check `api_key`; do not retry |
| 3 | rate limit exhausted | retry later |
| 4 | timeout | retry with a faster model; when the message says the remaining time budget was too short for the next retry (usually after rate limiting), raise `--timeout` or retry later |
| 5 | upstream error, or a truncated reply | see the next question |
| 6 | input too large | split it, or raise `--max-input-bytes` |
| 7 | missing config | fix per the stderr hint |
| 130 | interrupted | — |

**What does exit 5 with `error.type=incomplete` mean?** The stream carried content but never sent `finish_reason`, so the reply was most likely cut off (typical of a relay gateway losing its upstream). brain has already retried; do not treat the output as a valid conclusion, and resend with a different `-m`. Only if your gateway genuinely never sends `finish_reason` should you set `require_finish_reason: false` in `config.yaml` to let it through. Streams are read with LF or CRLF line endings, multi-line `data:` events and a leading BOM; CR-only line endings are not supported.

**Why decide when ask already exists?** They answer different kinds of questions:

| | `ask` (System 2) | `decide` (System 1) |
|---|---|---|
| Output | prose; format held by prompting | typed answers + probabilities (yes/no, choice, score), zero prose |
| Latency / cost | seconds, full chat price | sub-second, roughly 1/200th of chat pricing |
| Fits | judgments that need reasoning, explanation, trade-offs | classification and scoring that need no reasoning: reading order, investigation routing, queue triage |
| Parsing | host parses free text, which may not match expectations | plain `jq`; parsing cannot fail |

**Does decide need a special model?** Yes. It speaks TypeSafe's `/v1/systemone` protocol, so an ordinary chat model will not do. Configure it separately with `brain config set decide.model <ID>` (or `brain init`); `decide.base_url` and `decide.api_key` fall back to the top-level values.

**Why not call a classifier model's API yourself?** For a one-off, you can. `brain decide` removes the part that repeats on every task:

- **The agent writes the questions per task**: no fixed taxonomy up front. After looking at samples the agent writes the `choice` candidates and `criteria` (or adds yes/no questions with `--noul`), checks the request shape with `--dry-run` at no cost, then runs it.
- **state is assembled exactly like ask**: positional args, `-f`, piped stdin all work; multiple sources get XML tags automatically.
- **Config, auth, retries, timeouts, exit codes and the `--json` envelope match the other primitives**: the calling conventions a host agent already has carry over, and no glue code is rewritten.

**How do I handle a batch?** brain does no client-side batching: one call per sample, looped by the host (or `xargs -P` in parallel, within gateway rate limits); see the batch example under Decisions above. This is where the gain is largest: for intent classification over about 2,000 tickets, one `decide` per ticket is sub-second and near-free, while `ask` would mean 2,000 second-scale prose generations plus parsing.

## Status & roadmap

**:rocket: v0.13.7 released** (M0–M13) — milestone details in [DESIGN.md](DESIGN.md) section 7 (in Chinese).

| Milestone | Scope | Status |
| --- | --- | --- |
| M0 (MVP) | config system + `ask` (args/stdin/`-f`/`-i`/`-s`) + alias resolution + exit codes + `brain models` | ✅ done |
| M1 | SSE transport + heartbeat + failover/retry + `--json` + `brain ping` + release pipeline | ✅ done |
| M2 | `--stream` / `--show-thinking` / `brain init` | ✅ done (Homebrew tap pending) |
| M3 | `-e` reasoning-effort passthrough / `--json` error details (type/retryable/upstream_status/attempted_models) / `--quiet` / `--dry-run` / `ping -m` chain probing / `init` alias generation | ✅ done |
| M4 | `--max-output-tokens` output budget passthrough / `BRAIN_DEFAULT_MODEL` env | ✅ done |
| M5 | single-file config: config.yaml + models.yaml merged (breaking — aliases moved into the `aliases:` section, `BRAIN_MODELS` removed) | ✅ done |
| M6 | bilingual UI (zh/en) via locale/`BRAIN_LANG`/UTC+8 timezone detection; README in both languages | ✅ done |
| M7 | `brain compare` parallel independent sampling (alias = model-group shortcut, no per-leg failover, any leg OK → exit 0) / `--blind` anonymous review | ✅ done |
| M8 | `--extra-body` / `--extra-headers` generic passthrough (top-level JSON assign, reserved-key rejection, `@file`, visible in `--dry-run`) | ✅ done |
| M9 | `brain council` serial debate (blind-parallel round 1 + snake-serial rounds, lens-as-context, absence dropout, sunk-cost protection); v0.10.x additions: `--order snake/rotate/fixed` speaking-order strategies, rounds short flag `-C`→`-r` (breaking) | ✅ done |
| M10 | Multi-source input XML tagging (`<user_message>`/`<attachment>`/`<stdin>` + data-not-instructions system declaration); installer track: Windows Git Bash native support, layout-detecting in-place upgrade with SKILL.md/installer shipped from release tarballs, `--uninstall`; v0.11.3 additions: reserved-tag escaping in untrusted content (spoofed block boundaries / fabricated speeches impossible), `<attachment id>` sequence for citation | ✅ done |
| M11 | `brain draw` image generation (dual protocol Gemini native / OpenAI Images with name-based inference + `draw.type` override, draw config section with top-level fallback, unified `--aspect`/`--res`, `-i` reference images, auto-save + path on stdout); v0.11.4 additions: `--extra-body`/`--extra-headers` passthrough (top-level on openai, into imageConfig on gemini — grok-style private params) | ✅ done |
| M12 | `brain decide` decision primitive (System One typed judgments — yes/no, choice, score with probabilities; TypeSafe wire `/v1/systemone` only, state assembled like ask + `-Q`/`--noul` question channels, answers JSON on stdout, `--json` envelope, same-model retry only, images via escape hatch) | ✅ done |
| M13 | `brain update` delegated self-upgrade (three-layer discovery: `--skill-dir` / walk-up from real path / candidate table `~/.claude\|.codex\|.agents/skills/brain`; GitHub version check + zero-download `--check`; self-rename to `.old` against ETXTBSY/file locks, synchronous install.sh delegation with exit-code relay and failure rollback; no Go-native downloader) | ✅ done |

## Inspiration

The methodology at `brain`'s core — one question, several heterogeneous models, mutual second opinions and cross-validation — comes from how Jensen Huang described his own daily practice:

> "This is no different than getting three opinions. Three doctors' opinions. I do the same thing. I ask the same question of multiple AIs. And I ask them to compare each other's notes and then give me the best of all the answers. And so I think that process of critiquing, criticizing the answers enhances cognitive skills."
>
> — Jensen Huang, CNN's Fareed Zakaria GPS, July 13, 2025 ([CNN](https://www.cnn.com/2025/07/13/world/video/gps0713-nvidia-us-china-ai) · [coverage](https://www.businessinsider.com/ai-will-redefine-jobs-not-replace-them-nvidia-ceo-huang-2025-7))

That same month, at the China International Supply Chain Expo in Beijing, he was asked whether he uses DeepSeek. His answer: he runs four tools almost simultaneously — OpenAI, Gemini Pro, Claude, and Perplexity — giving them all the same question, letting them check each other's answers, and expecting this kind of multi-AI cross-checking to become a safety mechanism: different AIs forming redundancy, balance, and cross-validation among themselves.

`brain compare` (same question, many models, in parallel) and `brain council` (serial cross-examination, each model building on the last) engineer exactly this into a single command — genuinely independent cross-vendor models, with the adjudication always yours.

> The author also wishes to add a personal note of respect and support for Jensen Huang himself. From a booth at a Denny's diner in Silicon Valley, he carried a gaming-graphics company to the center of the AI era. Whatever storms swirl at the moment, the flaws do not dim the light — his engineer's honesty, his generosity to the developer community, and the respect and goodwill he showed China when he swapped his signature leather jacket for a Tang suit on a Beijing stage have always shone through. May he keep carrying AI toward empowerment for everyone.
>
> — icheer, Nov 2026

## Community

- [LINUX DO (`linux.do`)](https://linux.do/) — Where possible begins.
- [V2EX (`v2ex.com`)](https://www.v2ex.com/) — Way to explore.

## Contributing

Pull requests are welcome. For bug reports, include a minimal reproducible command and the behavior you expected; for fixes, add a regression test that fails before and passes after; for behavior changes, update DESIGN.md and `skills/brain/SKILL.md` alongside.

## License

MIT — see [LICENSE](LICENSE).
