# brain-cli

**English** | [简体中文](README.zh-CN.md)

<p align="center">
  <img src="banner.jpg" alt="brain — side-brain CLI for AI agents, with ask, compare, council, decide, and draw">
</p>

<p align="center">
  <a href="https://github.com/icheer/brain-cli/releases/latest"><img src="https://img.shields.io/github/v/release/icheer/brain-cli?logo=github&amp;color=2563eb&amp;label=release" alt="Latest release"></a>
  <a href="https://github.com/icheer/brain-cli/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/icheer/brain-cli/ci.yml?branch=main&amp;label=CI&amp;logo=githubactions&amp;logoColor=white" alt="CI on main"></a>
  <a href="blood/README.md"><img src="https://img.shields.io/badge/built_with-Blood-e11d48" alt="Built with Blood"></a>
  <a href="https://github.com/icheer/brain-cli/releases/latest"><img src="https://img.shields.io/badge/platform-Linux_%7C_macOS_%7C_Windows-8b5cf6" alt="Linux, macOS, Windows"></a>
  <a href="https://github.com/icheer/brain-cli/actions/workflows/native-smoke.yml"><img src="https://img.shields.io/badge/arch-amd64_%7C_arm64-0891b2" alt="Native tests for amd64 and arm64"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-f59e0b" alt="MIT license"></a>
</p>

> The repo is named `brain-cli`; the binary command is **`brain`**.

`brain` is a stateless command-line tool for consulting external models without delegating a task. Give it a question and the material to review: ask a single model with fallback (`ask`), sample several models in parallel without letting them see each other's first answers (`compare`), or put their answers through recorded multi-round cross-examination (`council`).

Coding agents and multi-agent orchestrators (such as Claude Code, Codex, or T3 Code) excel at delegating work that needs a repository checkout, shell access, and multi-turn action. `brain` fills the narrower slot between spawning another full agent and writing throwaway API scripts: one bounded CLI call that sends explicit text or images, executes no tools on the remote model's behalf, grants it no access to your workspace, and returns a predictable process contract (`stdout`, exit codes `0–7` / `130`, `--json`).

- **Bring your own API (BYOK)**: `brain` provides no model service of its own. Submitted prompts and attached files or images are sent to your configured endpoint (which may route through third-party gateways and model vendors) and incur API charges according to your provider.
- **No built-in judge**: `brain` returns the models' raw replies. You — or the host agent calling it — verify claims and make the final call.

## Who it's for

**`brain` is for people who don't take a single model's answer as the conclusion.**

They use AI to draft designs, code, or prose, assume the result may carry bias or error, and want one more vendor — or one more round — before adopting it. There are three ways to call it, and any of them works: from your own terminal, handed to an agent as its side brain, or built into an unattended script. `brain` draws no conclusion of its own; it puts other models' answers on the table, and the caller decides what to make of them — you, or an agent working on your behalf.

You need API access that reaches models from more than one vendor. One aggregator key (OpenRouter, for example) is enough.

## Highlights

- **Explicit material, bounded scope**: Stateless calls see only what you pass (`prompt`, `-f` files, `-i` images, or piped `stdin`, delimited with XML-style data tags). `brain` runs no tools for remote models and modifies no workspace files (only `draw` writes its generated image to disk).
- **Parallel blind sampling & multi-round clash**: `compare` queries multiple models concurrently so opening answers never influence each other (`--blind` replaces model names with `Model_A` / `Model_B`); `council` follows a blind opening round with serial rounds where seats critique earlier arguments and surface unresolved fault lines.
- **Programmable Unix contract**: `stdout` carries only model output, `stderr` carries heartbeats and diagnostics, exit codes (`0–7`, `130`) classify failure modes, and `--json` always emits a single JSON object on both success and error.
- **Hardened for real relay gateways**: Streaming SSE transport with a single overall deadline, detection of `HTTP 200` in-stream error payloads, and truncation guards that reject streams closed before `finish_reason`.

## Why brain? (vs. Subagents & Orchestrators)

`brain` does not compete with coding agents or multi-agent orchestrators on task execution; it separates **consulting a model** from **delegating work to an agent**.

| Dimension | Host subagent | Orchestrator delegation | Ad-hoc API script | `brain` |
| --- | --- | --- | --- | --- |
| **Primary job** | Scoped subtasks or repo exploration inside the current host | Delegating multi-step work (investigation, edits, test runs) across agent threads | One-off HTTP call written on the fly by you or an agent | Bounded model consultation and cross-examination |
| **Workspace & tool access** | Configured by the host (typically reads files or runs commands; read-only modes exist) | Configured per thread or worktree (full-access or restricted/read-only) | Unrestricted code execution in whatever script runs — but the remote model itself gets no workspace access | Executes no tools for remote models; grants no workspace access |
| **Input context** | Can browse the repo or inherit host context | Reads its checkout and thread brief | Assembled manually per script | Explicit only: sees just the prompt, `-f` files, `-i` images, and piped `stdin` you pass |
| **Process contract** | Host-specific report text and lifecycle | Thread summary or orchestrator status | Whatever error handling the script remembered to write | Portable across any shell, agent, or cron job: pure `stdout`, exit codes `0–7` / `130`, single-object `--json` |
| **Multi-model & gateway edge cases** | One task per spawned subagent | Coordinated manually across threads | Often misses SSE idle drops, `HTTP 200` in-stream errors, or truncated replies without `finish_reason`, and risks exposing keys in temp scripts | Built-in `compare` blind sampling, `council` turn-taking, `ask` fallback chains, and relay-truncation detection |

**When you don't need `brain`**:
- If answering the question requires searching the repository, running tests, or editing files, **delegate** to a subagent or orchestrator instead — that is investigation and execution, not consultation.
- If your host or orchestrator already provides a tool-free, cross-vendor consultation path that fits your workflow, `brain` is redundant inside that host.

**How they compose**: Have a coding agent or subagent gather the relevant code, constraints, and open questions into a brief or diff, run `brain compare` (or `brain council`) to stress-test it across vendors, and let you or your host agent check the objections against the codebase.

**Domain endpoints behind the same contract**: "No Function Calling" constrains `brain` as a client — it never executes tools locally — not what sits behind your endpoint. Bare chat models and OpenAI-compatible domain services (such as web-search or research endpoints) share the exact same text-in, text-out contract.

## 30-second start

### What your API access unlocks

| What you have | Primitives unlocked |
| --- | --- |
| One OpenAI Chat Completions-compatible model | `ask` |
| Multiple chat models behind one endpoint (e.g. an aggregator key) | `compare`, `council` (cross-vendor when you choose models from different providers) |
| A TypeSafe `/v1/systemone` endpoint (supported on OpenRouter and compatible gateways) | `decide` *(Optional Extension)* |
| A Gemini native or OpenAI Images-compatible endpoint | `draw` *(Optional Extension)* |

### Install

**Paste this to your coding agent**:

```text
Install the brain skill for me: https://github.com/icheer/brain-cli
```

Steps for the agent:

1. **Place the skill directory**: Copy or symlink `skills/brain/` into the host's skill directory — `~/.claude/skills/brain` (or `.claude/skills/brain` per project) for Claude Code, or usually `.agents/skills/brain` for other hosts.
2. **Ready via thin shim (or optional global link)**: `skills/brain/bin/brain` (macOS/Linux/Git Bash) and `skills/brain/bin/brain.cmd` (Windows CMD/PowerShell) are included directly in the skill directory. The first invocation automatically downloads the SHA256-verified ~600–750 KB Blood slim archive for the current platform into `bin/.brain` and `exec`s it cleanly (`stderr` notice only, pure `stdout`). Optionally run `bash install.sh --link` to also symlink `brain` into `/usr/local/bin` for direct terminal use.
3. **Self-check & user-side key setup**: Run `brain ping`. If unconfigured, `ping` exits `7` with setup hints — ask the **user to run `brain init` themselves in their own terminal**. The API key is typed directly into a local `0600` config file and must never pass through agent chat transcripts; agents must never type, fill in, or request plaintext keys on the user's behalf.

The binary works immediately in the current session; `SKILL.md` loads from the next agent session.

**Manual install, upgrade, and Windows**:

```bash
# Install into the skill directory (append --link to symlink into /usr/local/bin,
# or --global to install globally only, using sudo if needed)
bash skills/brain/install.sh --link

# Windows: run the exact same script in Git Bash (installs brain.exe; --global/--link
# defaults to ~/bin) or inside WSL.

# Upgrade in place (discovers the skill dir, updates binary + SKILL.md + install.sh;
# pass --check to inspect versions without downloading)
brain update

# Uninstall binaries and global links (idempotent; leaves config.yaml and skill docs untouched)
bash skills/brain/install.sh --uninstall

# Or download a release archive from https://github.com/icheer/brain-cli/releases
# See blood/README.md for the Blood source build.
```

**Linux installation** requires tar, gzip and one of curl, wget or Python 3. The launcher tries the system-libcurl build first. If it cannot start, the launcher verifies and installs the static build. For manual installation, choose the `_compat.tar.gz` archive. See [Linux compatibility](blood/docs/compat.md).

### Configure & run your first cross-check

An aggregator gateway lets one API key reach models from multiple vendors, which is the simplest way to run cross-vendor `compare` and `council`. A single vendor's official API works as well, limited to that vendor's models:

| Service | `base_url` |
| --- | --- |
| OpenRouter (multi-vendor aggregator) | `https://openrouter.ai/api/v1` |
| Requesty (multi-vendor aggregator) | `https://router.requesty.ai/v1` |
| Vercel AI Gateway (multi-vendor aggregator) | `https://ai-gateway.vercel.sh/v1` |
| DeepSeek | `https://api.deepseek.com/v1` |
| Moonshot / Kimi | `https://api.moonshot.cn/v1` (international: `https://api.moonshot.ai/v1`) |
| Zhipu | `https://open.bigmodel.cn/api/paas/v4` (international: `https://api.z.ai/api/paas/v4`) |

> **Credential & data safety**: Always run `brain init` (or `brain config set api_key <YOUR_KEY>`) in your own terminal so keys stay in your local `0600` `config.yaml` (or `BRAIN_API_KEY` in your shell environment) and out of agent logs. Do not attach `.env` files, credentials, or unredacted logs via `-f` — everything attached is transmitted to your configured endpoint.

```bash
# 1. Interactive setup in your own terminal: sets base_url, api_key, default_model,
#    and optionally maps aliases (fast / reason / coding / vision) from your gateway's live model list.
brain init

# Non-interactive alternative (run in your own terminal only, never via an agent):
# brain config set base_url https://openrouter.ai/api/v1
# brain config set api_key <YOUR_API_KEY>

# 2. Inspect available model IDs and verify connectivity
brain models
brain ping

# 3. Write a short design draft to stress-test
cat <<'EOF' > draft.md
Proposal: store webhook delivery retries in local SQLite on each API node
instead of adding Redis. Traffic is ~80 webhooks/sec across 3 stateless nodes;
failed deliveries retry with exponential backoff for up to 24 hours.
EOF

# 4. Ask two models from different vendors in parallel (--blind hides brand names as Model_A / Model_B).
#    Replace <model-a>,<model-b> with two model IDs from `brain models`
#    (or pass `-m reason` if you mapped a multi-model `reason` alias during `brain init`).
brain compare -m <model-a>,<model-b> --blind -f draft.md \
  "What is the single strongest failure mode that could break this design in production?"
```

Illustrative output format (layout only — not actual model output):

```text
===== model: Model_A =====
Node replacement during deploys or autoscaling wipes local SQLite files, silently dropping up to 24 hours of queued webhook retries...


===== model: Model_B =====
Without shared coordination, a flapping downstream endpoint can stack uneven retry backlogs on one node while health checks still see stateless API pods...
```

### Core primitives: compare, ask, council

Aliases such as `fast`, `reason`, `coding`, and `vision` are created only if you map them during `brain init` (or edit `config.yaml` — see [config.example.yaml](config.example.yaml), which also shows custom group aliases like `panel`). Without aliases configured, pass literal model IDs from `brain models` to `-m`.

| Primitive | Topology | Request & token cost formula | When to choose it |
| --- | --- | --- | --- |
| `compare` *(recommended default)* | Parallel: each model answers the same prompt without seeing the others; no cross-model failover | `N` inputs + `N` outputs (`N` = resolved models) | Surfacing blind spots and genuine disagreements across vendors without anchoring or conformity |
| `ask` | Single active call; if `-m` is an alias, fails over along its fallback chain before returning | `1` input + `1` output (plus retries on transient errors) | Quick external review, log or chart inspection, or drafted text when one second opinion is enough |
| `council` | Round 1 blind-parallel, rounds `2..R` serial with a growing transcript (default `R = 2`); no cross-model failover | `seats × rounds` generations; each speech in round `r > 1` carries the base prompt **plus all prior speeches** | Forcing models to answer each other's counterexamples and expose root fault lines when first-round replies talk past each other |

```bash
# compare: parallel blind check, plain text or structured JSON
brain compare -m reason --blind -f draft.md "What assumptions in this draft are unverified?"
brain compare -m reason -f draft.md --json "What assumptions in this draft are unverified?" \
  | jq -r '.responses[] | select(.ok) | .content'

# ask: single consultation with file attachments, piped stdin, or images
brain ask -m reason -e high -f draft.md "List concrete rollback criteria for this proposal"
git diff | brain ask -m coding "Check this diff for race conditions or leaked handles"
brain ask -m vision -i architecture.png "Identify single points of failure in this diagram"

# council: multi-round cross-examination (default 2 rounds: blind opening + serial closing round)
brain council -m <model-a> -m <model-b> -f draft.md \
  "Should we keep local SQLite retries or move retry state to a shared store?"

# Assigning perspectives (lenses) via -s:
# With --blind, address seats as Model_A, Model_B, ... (eliminates brand bias and works with aliases).
# Without --blind, the table must spell out resolved model IDs — seats never see alias names like `reason` or `panel`.
brain council -m reason --blind -f draft.md \
  -s "Seat lenses: Model_A = durability & node replacement; Model_B = operational simplicity & failure isolation" \
  "Review whether this design is safe to ship"
```

## Programmable contract

- **Clean stream separation**: `stdout` carries only model output (prose in `ask`, `===== model: ... =====` sections in `compare` / `council`, compact answers JSON in `decide`, saved file path in `draw`), terminated by a single `\n`. Local 15-second progress heartbeats, retry/failover notices, warnings, and timing go to `stderr` (`-q` / `--quiet` suppresses non-error chatter). Never match `stderr` text in scripts — its language switches between English and Chinese (`BRAIN_LANG` / locale / UTC+8 fallback).
- **Constant single-object `--json`**: On both success and failure (including semantic flag validation errors after CLI flag parsing), `--json` writes exactly one JSON object to `stdout` with `error.code` matching the process exit code.
- **Exit codes**:

| Exit code | Meaning | Caller action |
| --- | --- | --- |
| `0` | Command succeeded (see partial-success rules below for `compare` / `council`) | Inspect output or `--json` completion fields |
| `1` | Usage/validation error, or output was generated but writing to `stdout` failed (e.g. full disk) | Fix arguments, or check disk/redirection target — output was not delivered |
| `2` | Authentication failure (`401` / `403`) | Check `api_key`; do not retry |
| `3` | Rate limit exhausted after retries (`429`) | Back off and retry later |
| `4` | Overall timeout budget exceeded (or remaining budget too short for next retry backoff) | Switch to a faster model, raise `--timeout`, or retry later |
| `5` | Upstream/network failure, or truncated stream (`error.type=incomplete`) | Retry with another `-m` model |
| `6` | Input text exceeds `--max-input-bytes` (default 1 MiB; checked without silent truncation) | Split input or raise `--max-input-bytes` |
| `7` | Missing or unreadable configuration (`base_url`, `api_key`, or required model key) | Fix configuration per `stderr` hint |
| `130` | Interrupted (`SIGINT`); `council` still flushes speeches collected so far | — |

- **Partial-success contract in `compare` and `council`**:
  - `compare` exits `0` as long as **at least 1 leg succeeds**; failed legs are omitted from plain-text `stdout` and reported on `stderr` and in `--json` (`responses[].ok`).
  - `council` retries a failing seat on the same model only, marks it `absent` if it still fails, and drops it from later rounds. If **fewer than 2 active seats remain**, `council` stops early, outputs the speeches already collected, and still exits `0` (`--json` reports `status: "partial"`).
  - For unattended pipelines, `exit 0` means you received usable output, **not** that every requested seat answered. Check `[.responses[] | select(.ok)] | length` (in `compare --json`) or `.status == "completed"` (in `council --json`) when your workflow requires a multi-seat quorum.
- **Relay-truncation detection (`error.type=incomplete`)**: Many relay gateways close SSE streams cleanly with `[DONE]` even when their upstream connection dropped mid-sentence. `brain` requires a non-empty `finish_reason` to consider a reply complete; streams without one are discarded in non-streaming mode, retried/failed over within the timeout budget, and fail with exit `5` (`error.type=incomplete`) if unrecovered. Set `require_finish_reason: false` in `config.yaml` only if your gateway genuinely never emits `finish_reason`.
- **Multi-source XML framing & request passthrough**: Combining positional text, repeatable `-f` files, and piped `stdin` wraps each block in `<user_message>`, `<attachment id=N path="...">`, and `<stdin>` tags (escaping tag-colliding sequences inside untrusted content) alongside a data-not-instructions system note. Prompt delimiters clarify boundaries for the model but are not a security sandbox — keep instructions in the prompt or `-s`, and keep secrets out of attachments. Tune reasoning or length with `-e` / `--max-output-tokens`, pass vendor- or gateway-specific JSON fields and headers via `--extra-body` / `--extra-headers` (inline or `@file`), and preview the exact assembled payload at zero network cost with `--dry-run`.

## Optional extensions

### Typed classification & scoring: brain decide

`brain decide` requires an endpoint implementing the TypeSafe `/v1/systemone` protocol — available on OpenRouter (e.g. `https://openrouter.ai/api/v1/systemone`, derived automatically from your `base_url`) as well as dedicated TypeSafe-compatible gateways; run `brain models` to inspect decision models currently offered by your gateway.

Unlike `ask` (which generates prose for reasoning, explanation, and trade-offs), `decide` evaluates one or more orthogonal typed questions (`noul` yes/no, `choice`, or `score`) against an input `state` and emits compact JSON answers with probabilities and zero prose (`stdout` is raw answers JSON; `--json` wraps it in the standard envelope). Same-model retries apply, with no cross-model failover so probability calibration does not shift mid-batch.

Typed output guarantees JSON structure when the call succeeds, not factual accuracy — callers must still check exit codes and expected keys, and restrict `decide` to reversible routing, ranking, and queue triage rather than reasoning judgments or irreversible actions.

```bash
# Configure once (decide.base_url and decide.api_key fall back to top-level config;
# run in your own terminal, check `brain models` for available decision model IDs)
brain config set decide.model <decide-model-id>

# Single yes/no shorthand (--noul, repeatable) or choice/score map (-Q)
brain decide --noul "is_urgent=does this ticket report a service outage" \
  "Checkout requests have returned HTTP 502 for all users since 14:10 UTC."

brain decide -Q '{"dept":{"type":"choice","instructions":"primary team","criteria":{"billing":"charges, refunds, invoices","technical":"errors or broken behavior"}}}' \
  "I was charged twice on my November invoice."

# Batch triage over tickets.tsv (ID<TAB>body): brain does no client-side batching.
# Verify the merged request shape with --dry-run (zero network, zero cost), then loop in shell:
cat <<'EOF' > intent.json
{"intent":{"type":"choice","instructions":"what is this ticket mainly about",
  "criteria":{"billing":"charges, refunds, invoices","bug":"errors or unexpected results","howto":"operation or configuration questions"}}}
EOF

brain decide --dry-run -Q @intent.json "Sample ticket body"

while IFS=$'\t' read -r id text; do
  printf '%s\t' "$id"
  brain decide -q -Q @intent.json "$text" </dev/null | jq -r '.intent.choice'
done < tickets.tsv
# `</dev/null` disconnects the loop's file stdin so `brain` does not consume remaining rows as piped state
```

### Image generation & editing: brain draw

`brain draw` requires a Gemini native (`:generateContent`) or OpenAI Images (`/v1/images/generations` and `/v1/images/edits`) compatible endpoint.

Each call generates one image, saves it atomically to disk (current working directory, falling back to the system temp directory), and prints only the saved file path on `stdout` (or the standard single object with `--json`). Protocol is inferred from the model name (`gemini` in the name uses Gemini native; anything else uses OpenAI Images; override via `draw.type`). `--aspect` and `--res` translate across both protocols, `-i <local-file>` switches to reference-image editing, and `--extra-body` passes provider-specific fields. Because image endpoints bill per generation, `draw` performs **no automatic retries**.

```bash
# Configure once (draw.base_url and draw.api_key fall back to top-level config)
brain config set draw.model <image-model-id>

brain draw --aspect 16:9 --res 1K "minimalist technical diagram of three services exchanging events, clean vector style"
brain draw -i sketch.png "convert this rough wireframe into a clean flat illustration"
brain draw --dry-run --aspect 1:1 --res 2K "monochrome CLI mascot icon"
```

## FAQ

**Why does the same alias behave differently in `ask` vs. `compare` and `council`?**
In `ask`, an alias is a **fallback chain**: `brain` calls the first model and steps to the next only if the current one fails before streaming output. In `compare` and `council`, an alias is a **model-group shortcut**: it expands to every model in the list, each taking its own leg or seat with same-model retries only — silently swapping models mid-comparison would obscure which model argued what.

**Why doesn't `brain` include a built-in judge to summarize `compare` or `council`?**
A built-in judge is just one more model summarizing other models, adding another layer that can hallucinate or smooth over crucial minority objections. `brain` returns the raw replies (and supports `--blind` to mask brand names as `Model_A` / `Model_B`) so you or your host agent can inspect both convergence points and fault lines directly.

**`brain` cannot see my repository or chat history. How should I pass context?**
Pass files with `-f` (repeatable), images with `-i`, or pipe command output (`git diff | brain compare ...`). Put your actual question and instructions in the prompt argument or `-s`, not inside `-f` attachments (attachments are declared to the model as reference data). Use `--dry-run` to inspect the assembled payload locally before sending, and never attach secrets or credentials.

**Can I use more than one endpoint?**
A single `config.yaml` points top-level chat calls at one `base_url` (with optional overrides under `decide.base_url` and `draw.base_url`). To mix models across separate gateways, either front them with an aggregator gateway or point `BRAIN_CONFIG=/path/to/other.yaml` (or `BRAIN_BASE_URL` / `BRAIN_API_KEY`) per invocation.

## Status

Current release: **v0.14.1** (Blood slim native binaries ~1 MB for macOS, Linux, and Windows on `amd64` / `arm64`, plus thin skill shims with lazy download; the archived pure-Go implementation is preserved on the [`archive/golang`](https://github.com/icheer/brain-cli/tree/archive/golang) branch). Release notes and binaries are on [GitHub Releases](https://github.com/icheer/brain-cli/releases); architecture decisions (Section 0) and milestone history, M0–M13 (Section 7), are documented in [DESIGN.md](DESIGN.md) (in Chinese).

## Inspiration

The methodology at `brain`'s core — one question, several heterogeneous models, mutual second opinions and cross-validation — comes from how Jensen Huang described his own daily practice:

> "This is no different than getting three opinions. Three doctors' opinions. I do the same thing. I ask the same question of multiple AIs. And I ask them to compare each other's notes and then give me the best of all the answers. And so I think that process of critiquing, criticizing the answers enhances cognitive skills."
>
> — Jensen Huang, CNN's Fareed Zakaria GPS, July 13, 2025 ([CNN](https://www.cnn.com/2025/07/13/world/video/gps0713-nvidia-us-china-ai) · [coverage](https://www.businessinsider.com/ai-will-redefine-jobs-not-replace-them-nvidia-ceo-huang-2025-7))

That same month, at the China International Supply Chain Expo in Beijing, he was asked whether he uses DeepSeek. His answer: he runs four tools almost simultaneously — OpenAI, Gemini Pro, Claude, and Perplexity — giving them all the same question, letting them check each other's answers, and expecting this kind of multi-AI cross-checking to become a safety mechanism: different AIs forming redundancy, balance, and cross-validation among themselves.

`brain compare` (same question, many models, mutually unseen first answers) and `brain council` (serial cross-examination, each model responding to the last) engineer this workflow into a single command across model vendors, with the adjudication always yours.

> The author also wishes to add a personal note of respect and support for Jensen Huang himself. From a booth at a Denny's diner in Silicon Valley, he carried a gaming-graphics company to the center of the AI era. Whatever storms swirl at the moment, the flaws do not dim the light — his engineer's honesty, his generosity to the developer community, and the respect and goodwill he showed China when he swapped his signature leather jacket for a Tang suit on a Beijing stage have always shone through. May he keep carrying AI toward empowerment for everyone.
>
> — icheer, Nov 2026

## Community

- [LINUX DO (`linux.do`)](https://linux.do/) — Where possible begins.
- [V2EX (`v2ex.com`)](https://www.v2ex.com/) — Way to explore.

## Contributing

Pull requests are welcome. For bug reports, include a minimal reproducible command and the behavior you expected; for fixes, add a regression test that fails before and passes after; for behavior changes, update [DESIGN.md](DESIGN.md) and [skills/brain/SKILL.md](skills/brain/SKILL.md) alongside.

## License

MIT — see [LICENSE](LICENSE).
