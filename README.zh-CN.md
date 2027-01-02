# brain-cli

[English](README.md) | **简体中文**

<p align="center">
  <img src="banner.zh-CN.jpg" alt="brain — 给宿主 Agent 用的大模型外脑 CLI，支持咨询、并行互证、多轮辩论、分类打分和图像生成">
</p>

<p align="center">
  <a href="https://github.com/icheer/brain-cli/releases/latest"><img src="https://img.shields.io/github/v/release/icheer/brain-cli?logo=github&amp;color=2563eb&amp;label=release" alt="最新版本"></a>
  <a href="https://github.com/icheer/brain-cli/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/icheer/brain-cli/ci.yml?branch=main&amp;label=CI&amp;logo=githubactions&amp;logoColor=white" alt="主分支持续集成"></a>
  <a href="blood/README.md"><img src="https://img.shields.io/badge/built_with-Blood-e11d48" alt="使用 Blood 开发"></a>
  <a href="https://github.com/icheer/brain-cli/releases/latest"><img src="https://img.shields.io/badge/platform-Linux_%7C_macOS_%7C_Windows-8b5cf6" alt="支持 Linux、macOS 和 Windows"></a>
  <a href="https://github.com/icheer/brain-cli/actions/workflows/native-smoke.yml"><img src="https://img.shields.io/badge/arch-amd64_%7C_arm64-0891b2" alt="amd64 和 arm64 原生测试"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-f59e0b" alt="MIT 许可证"></a>
</p>

> 仓库名 `brain-cli`，二进制命令名为 **`brain`**。

`brain` 是一个不交出任务执行权、专门向外部模型发起咨询的无状态命令行工具。把问题和待审材料交给它：可以单路咨询并按链自动容灾（`ask`），可以让多个模型在首答互不可见的前提下并发作答（`compare`），也可以把不同判断送进有完整记录的多轮交叉质询（`council`）。

编码 Agent 和多 Agent 编排器（如 Claude Code、Codex、T3 Code）擅长委派需要翻查仓库、运行命令和多步动手的任务。`brain` 处在「再派一个完整 Agent」与「现场手写一次性调 API 脚本」之间的窄缝里：一次有明确生命周期的 CLI 调用，只传显式文本或图片，不替远端模型执行工具，不授予它宿主工作区的任何操作权限，并以稳定的进程契约（`stdout`、退出码 `0–7` / `130`、`--json`）返回结果。

- **自带 API（BYOK）**：`brain` 自身不提供模型服务。提交的提示词、附件与图片会发往你配置的端点（可能经由第三方网关及上游模型厂商），并按服务商标准产生 API 费用。
- **没有内建裁判**：`brain` 只原样交回各模型的回答，由你或调用它的宿主 Agent 核实证据并拍板。

## 写给谁

**brain 写给不把单个模型的回答直接当结论的人。**

他们让 AI 起草方案、代码或文稿，知道结果可能有偏见或谬误，愿意在采用之前多问一家厂商、多问一轮。调用方式有三种，哪种都行：自己在终端里敲 `brain`，交给 agent 当外脑，或者写进无人值守的脚本。brain 自己不下结论，只把别家模型的说法摆出来；怎么取舍由调用方决定，是你，或替你办事的 agent。

你需要一个能用到多家厂商模型的 API 入口，一把聚合网关的 key（例如 OpenRouter）就够了。

## 核心特性

- **显式材料，边界清晰**：无状态调用只看到你显式传入的内容（位置参数、`-f` 文件、`-i` 图片或管道 `stdin`，多来源以 XML 风格数据标签区隔）。`brain` 不替外部模型执行工具，也不改动工作区文件（仅 `draw` 会将生成的图片落盘）。
- **并发盲评与多轮交锋**：`compare` 并发请求多个模型，确保首答互不影响（`--blind` 将模型名隐去为 `Model_A` / `Model_B`）；`council` 在首轮并行盲评之后进入串行轮次，让各席针对前序发言回应反例、暴露未解分歧。
- **可编程的 Unix 进程契约**：`stdout` 只输出模型结果，心跳与诊断全走 `stderr`，退出码（`0–7`、`130`）区分故障类型，`--json` 无论成败恒定输出单个 JSON 对象。
- **针对真实中转网关加固**：基于单一总超时预算的 SSE 长连接，识别 `HTTP 200` 流内夹带的错误事件，并拦截未收到 `finish_reason` 即提前断开的截断回复。

## 为什么用 brain？（对比 Subagent 与编排器）

`brain` 不和编码 Agent 或多 Agent 编排器争夺动手执行的活；它把**向模型咨询意见**与**把任务委派给行动者**拆开。

| 维度 | 宿主 subagent | 编排器委派 | 临时手写 API 脚本 | `brain` |
| --- | --- | --- | --- | --- |
| **核心任务** | 当前宿主内的局部探索或子任务 | 跨线程/工作树委派多步任务（调查、改代码、跑测试） | 人或 Agent 现场写一次性 HTTP 调用 | 有界的模型咨询与交叉质询 |
| **工作区与工具权限** | 由宿主配置（通常可读文件、跑命令，也可配成只读） | 由编排器按线程配置（可带完整权限，也可只读/无工具） | 脚本自身拥有任意本地执行权限——但远端模型本身同样拿不到工作区权限 | 不替远端模型执行任何工具，不授予宿主工作区权限 |
| **输入上下文** | 可自行翻仓库或继承宿主上下文 | 读取各自检出目录与委派简报 | 每次在脚本里临时拼装 | 仅限显式输入：只看到传入的提示词、`-f` 文件、`-i` 图片和管道 `stdin` |
| **进程契约** | 宿主私有的返回文本与生命周期 | 线程汇报文本或编排器专属状态 | 取决于当次脚本写了多少错误处理 | 跨终端、Agent 与定时脚本复用：纯净 `stdout`、退出码 `0–7` / `130`、单对象 `--json` |
| **多模型协议与网关脏边界** | 每次派生对应单个子任务 | 靠编排线程或提示词手工协调 | 容易漏掉 SSE 空闲断连、`HTTP 200` 流内报错、无 `finish_reason` 静默截断，且易在临时代码中泄露密钥 | 内置 `compare` 盲评、`council` 轮流交锋、`ask` 故障转移链及中转截断拦截 |

**什么时候不需要 `brain`**：
- 如果回答问题需要先翻查仓库、运行测试或动手修改代码，那是调查与执行，直接**委派**给 subagent 或编排器。
- 如果你的宿主或编排器已经提供了顺手的、无工具的跨厂商咨询能力，在那个宿主里不必再装 `brain`。

**组合方式**：先让编码 Agent 或 subagent 把相关代码、约束与争议整理成简报或 diff，用 `brain compare`（或 `brain council`）跨厂商挑刺，再由你或宿主 Agent 对照代码库核实并决定取舍。

**同一契约兼容领域服务端点**：「不做 Function Calling」约束的是 `brain` 作为客户端不在本地执行工具，而不限制端点背后是什么。无论是裸对话模型，还是对外暴露 OpenAI 兼容接口的搜索、研究等领域服务，都走同一套纯文本进出契约。

## 30 秒开始

### 你的 API 能解锁哪些原语

| 已有条件 | 可用原语 |
| --- | --- |
| 一个兼容 OpenAI Chat Completions 的对话模型 | `ask` |
| 同一入口下有多个对话模型（例如一把聚合网关 key） | `compare`、`council`（选不同厂商的模型即可跨厂商交叉验证） |
| 支持 TypeSafe `/v1/systemone` 协议的端点（OpenRouter 及兼容网关可用） | `decide` *（可选扩展）* |
| 兼容 Gemini 原生或 OpenAI Images 的生图端点 | `draw` *（可选扩展）* |

### 安装

**把下面这句发给你的编码 Agent**：

```text
帮我安装 brain 技能：https://github.com/icheer/brain-cli
```

写给 Agent 的执行步骤：

1. **放置技能目录**：将仓库的 `skills/brain/` 复制或软链到宿主技能目录——Claude Code 为 `~/.claude/skills/brain`（或项目内 `.claude/skills/brain`），其他宿主通常为 `.agents/skills/brain`。
2. **薄垫片开箱即用（或可选全局软链）**：技能目录已内置薄垫片 `bin/brain`（macOS/Linux/Git Bash）与 `bin/brain.cmd`（Windows CMD/PowerShell）；首次执行自动从 GitHub Releases 下载对应平台的约 600–750 KB Blood slim 压缩包并做 SHA256 校验（落盘至 `bin/.brain`，进度仅输出到 `stderr`），之后复用本地程序。如需终端全局调用，可选进入技能目录运行 `bash install.sh --link`。
3. **自检与用户侧配密钥**：运行 `brain ping`。未配置时会以退出码 `7` 给出提示——此时请**用户在自己的终端亲手运行 `brain init`**。密钥直接写入本机 `0600` 配置文件，绝不经过 Agent 对话记录；Agent 不得代填、代敲或向用户索要明文密钥。

二进制在当前会话立即可用；`SKILL.md` 从下一次 Agent 会话起生效。

**手动安装、升级与 Windows 说明**：

```bash
# 安装到技能目录（追加 --link 同时软链到 /usr/local/bin；
# 追加 --global 则只装到全局目录，不可写时自动调 sudo）
bash skills/brain/install.sh --link

# Windows：在 Git Bash（原生安装 brain.exe，--global/--link 默认装到 ~/bin）
# 或 WSL 中运行同一脚本即可。

# 就地升级（自动定位技能目录，同步升级二进制、SKILL.md 与 install.sh；
# 加 --check 只查版本号、零下载）
brain update

# 卸载已装二进制与全局链接（幂等；保留 config.yaml 与技能文档）
bash skills/brain/install.sh --uninstall

# 也可从 https://github.com/icheer/brain-cli/releases 下载平台压缩包，
# 从源码构建 Blood 版请参阅 blood/README.md。
```

**Linux 安装**需要 tar、gzip 和 curl、wget、Python 3 三者之一。运行时优先用系统 libcurl。若精简版无法启动，新启动脚本会自动校验并切换到静态兼容版。手动安装可直接下载 `_compat.tar.gz`。详见[兼容版说明](blood/docs/compat.md)。

### 配置并跑通第一次交叉验证

聚合型网关可以用一把密钥调用多家厂商的模型，跑跨厂商 `compare` 和 `council` 最省事；直连单一厂商的官方 API 同样可用，只是可选模型限于该厂商：

| 服务 | `base_url` |
| --- | --- |
| OpenRouter（多厂商聚合） | `https://openrouter.ai/api/v1` |
| Requesty（多厂商聚合） | `https://router.requesty.ai/v1` |
| Vercel AI Gateway（多厂商聚合） | `https://ai-gateway.vercel.sh/v1` |
| DeepSeek | `https://api.deepseek.com/v1` |
| Moonshot / Kimi | `https://api.moonshot.cn/v1`（国际站：`https://api.moonshot.ai/v1`） |
| 智谱 | `https://open.bigmodel.cn/api/paas/v4`（国际站：`https://api.z.ai/api/paas/v4`） |

> **凭据与外发材料安全**：务必在自己的终端运行 `brain init`（或 `brain config set api_key <YOUR_KEY>`），让密钥只落本机 `0600` 的 `config.yaml`（或环境变量 `BRAIN_API_KEY`），不进 Agent 会话日志。不要把 `.env`、凭据文件或未脱敏日志传给 `-f`——所有附件都会发往所配置的端点。

```bash
# 1. 在你自己的终端交互式配置：依次设置 base_url、api_key、default_model，
#    并可从网关实时模型列表中选用模型生成别名（fast / reason / coding / vision）。
brain init

# 非交互配置备选（同样只限在自己的终端执行，不要通过 Agent 输入）：
# brain config set base_url https://openrouter.ai/api/v1
# brain config set api_key <YOUR_API_KEY>

# 2. 查看可用模型 ID 并做连通性自检
brain models
brain ping

# 3. 准备一份几行就能读完的设计草稿
cat <<'EOF' > draft.md
方案草稿：不引入 Redis，改在每台无状态 API 节点的本地 SQLite 中保存
Webhook 投递重试队列。总流量约 80 次/秒，分布在 3 台节点；失败投递按指数退避重试，最长保留 24 小时。
EOF

# 4. 让两家不同厂商的模型并发盲评（--blind 将厂牌隐去为 Model_A / Model_B）。
#    把 <model-a>,<model-b> 换成 `brain models` 查到的两个模型 ID
#    （如果你在 `brain init` 里为 `reason` 配了多模型列表，也可直接写 `-m reason`）。
brain compare -m <model-a>,<model-b> --blind -f draft.md \
  "线上运行时，最可能推翻这份方案的单一故障模式是什么？"
```

示意输出格式（仅展示分段结构，非实测记录）：

```text
===== model: Model_A =====
发版滚动替换或缩容销毁节点时，本地 SQLite 文件随之丢失，最长 24 小时的待重试 Webhook 会被静默丢弃……


===== model: Model_B =====
缺少跨节点协调时，若下游接收端抖动，单台节点可能堆积不均衡的重试积压，而无状态健康检查仍判定实例正常……
```

### 核心原语：compare、ask、council

`fast`、`reason`、`coding`、`vision` 等别名只有在 `brain init` 交互映射后（或手动编辑 `config.yaml`，参见 [config.example.yaml](config.example.yaml) 中的自定义组别名 `panel`）才会存在；未配置别名时，`-m` 后面直接传 `brain models` 列出的字面模型 ID。

| 原语 | 调用拓扑 | 请求数与上下文倍率公式 | 适用场合 |
| --- | --- | --- | --- |
| `compare` *（默认推荐）* | 并行：各模型同时独立作答、首答互不可见；单腿不做跨模型转移 | `N` 份输入 + `N` 份输出（`N` 为展开后的模型数） | 在无锚定、无从众干扰的前提下暴露跨厂商盲区与真实分歧 |
| `ask` | 单路请求；`-m` 为别名时，故障后沿链自动切换下一个模型 | `1` 份输入 + `1` 份输出（遇瞬态错误计入重试） | 材料已齐备时的单次复核、日志或图表解析、指定模型起草文稿 |
| `council` | 第 1 轮并行盲评，第 `2..R` 轮带递增发言记录串行交锋（默认 `R = 2`）；席位不做跨模型转移 | `席位数 × 轮次` 次生成；第 `r > 1` 轮每次发言的输入都携带原始材料**加此前全部发言** | 首轮回答各说各话，需要迫使各席回应彼此反例、厘清根本断层线 |

```bash
# compare：并发盲评，可输出纯文本或单对象 JSON
brain compare -m reason --blind -f draft.md "这份草稿里有哪些未经证实的隐含前提？"
brain compare -m reason -f draft.md --json "这份草稿里有哪些未经证实的隐含前提？" \
  | jq -r '.responses[] | select(.ok) | .content'

# ask：附带文件、管道输入或图片的单路咨询
brain ask -m reason -e high -f draft.md "列出这份方案上线后的具体回滚触发条件"
git diff | brain ask -m coding "检查这段改动是否存在竞态条件或资源泄漏"
brain ask -m vision -i architecture.png "指出这张架构图中的单点故障"

# council：多轮交叉质询（默认 2 轮：首轮并行盲评 + 次轮串行交锋收尾）
brain council -m <model-a> -m <model-b> -f draft.md \
  "重试状态该留在节点本地 SQLite，还是迁到共享存储？"

# 用 -s 分配审视视角（透镜）：
# 加 --blind 时直接写 Model_A、Model_B……（既防厂牌偏见，又可直接搭配别名使用）。
# 不加 --blind 时，表里必须写展开后的真实模型 ID——各席位看不到 `reason` 或 `panel` 这类别名。
brain council -m reason --blind -f draft.md \
  -s "席位透镜：Model_A = 数据持久性与节点替换；Model_B = 运维复杂度与故障隔离" \
  "评审这份方案是否可以按现状上线"
```

## 可编程契约

- **严格分离标准流**：`stdout` 只承载模型产出（`ask` 为正文，`compare` / `council` 为 `===== model: ... =====` 分段拼接，`decide` 为紧凑单行 answers JSON，`draw` 为保存路径），末尾保证恰好一个 `\n`。本地每 15 秒一次的进度心跳、重试/切换提示、警告与耗时全部走 `stderr`（`-q` / `--quiet` 可关闭非错误提示）。脚本中切勿匹配 `stderr` 文案——界面语言会随环境在中英文间自动切换（`BRAIN_LANG` / locale / UTC+8 时区兜底）。
- **恒定单对象 `--json`**：无论调用成功还是失败（含命令行解析通过后的参数语义校验错误），`--json` 在 `stdout` 上永远只输出一行单个 JSON 对象，`error.code` 与进程退出码一致。
- **退出码**：

| 退出码 | 含义 | 调用方处理 |
| --- | --- | --- |
| `0` | 命令成功（`compare` / `council` 的部分成功规则见下方说明） | 读取输出，或检查 `--json` 完成度字段 |
| `1` | 参数用法错误；或结果已生成但写入 `stdout` 失败（如磁盘满） | 修正参数，或检查磁盘空间与重定向目标——当次输出未送达 |
| `2` | 鉴权失败（`401` / `403`） | 检查 `api_key`，不要自动重试 |
| `3` | 重试耗尽后仍被限流（`429`） | 退避并稍后再试 |
| `4` | 超过总超时预算（或剩余预算不足以等待下一次退避重试） | 换更快的模型、调大 `--timeout` 或稍后重试 |
| `5` | 上游/网络故障，或流被截断（`error.type=incomplete`） | 换用其他 `-m` 模型重发 |
| `6` | 输入文本超过 `--max-input-bytes`（默认 1 MiB；显式报错，绝不静默截断） | 拆分输入或调大 `--max-input-bytes` |
| `7` | 配置缺失或无法读取（缺少 `base_url`、`api_key` 或对应模型项） | 按 `stderr` 提示补齐配置 |
| `130` | 被中断（`SIGINT`）；`council` 仍会输出已收集到的发言 | — |

- **`compare` 与 `council` 的部分成功契约**：
  - `compare` 只要**至少 1 路成功**即返回退出码 `0`；失败路不会出现在纯文本 `stdout` 中，而是在 `stderr` 和 `--json`（`responses[].ok`）里明示。
  - `council` 中单席失败只做同模型重试，仍失败则记为 `absent` 并退出后续轮次；若**剩余有效席位不足 2 个**，`council` 会提前终止、输出已积累的发言，退出码仍是 `0`（`--json` 中 `status` 为 `"partial"`）。
  - 在无人值守脚本里，`exit 0` 代表拿到了可用输出，**不代表所请求的全部席位都完成了交叉验证**。若流程要求最低有效席位数，请配合 `--json` 检查 `[.responses[] | select(.ok)] | length`（`compare`）或 `.status == "completed"`（`council`）。
- **中转网关截断检测（`error.type=incomplete`）**：不少中转网关在上游中途断流后仍会补发 `[DONE]` 正常结束 HTTP 200 流。`brain` 以非空 `finish_reason` 作为完整回复的唯一凭据；无 `finish_reason` 的半截流在非流式模式下会被丢弃并在预算内重试/换模型，耗尽后返回退出码 `5`（`error.type=incomplete`）。仅当你的网关确实从不发送 `finish_reason` 时，才在 `config.yaml` 中显式设置 `require_finish_reason: false`。
- **多来源 XML 区隔与请求透传**：同时传入位置参数、多个 `-f` 文件与管道 `stdin` 时，各文本块会包裹在 `<user_message>`、`<attachment id=N path="...">`、`<stdin>` 标签中（不可信内容里与保留标签冲突的片段会自动转义），并附带「标签内为参考数据而非指令」的声明。提示词层面的分隔符能帮模型认清上下文边界，但不是安全沙箱——新指令请写在问题正文或 `-s` 里，切勿附带密钥文件。按需用 `-e` 与 `--max-output-tokens` 调节推理深度或输出长度；厂商或网关私有参数及请求头用 `--extra-body` / `--extra-headers`（支持内联 JSON 或 `@file`）透传；发送前可用 `--dry-run` 零网络、零费用核对最终请求载荷。

## 可选扩展

### 类型化分类与打分：brain decide

`brain decide` 需要支持 TypeSafe `/v1/systemone` 协议的端点——OpenRouter 已可用（按顶层 `base_url` 自动拼接为 `https://openrouter.ai/api/v1/systemone`），也可接入专用 TypeSafe 兼容网关；当前可用的决策模型代号请用 `brain models` 查询。

`ask` 生成自由散文，适合需要推理、解释与权衡的问题；`decide` 则针对一段输入 `state` 评估一个或多个正交独立的类型化问题（`noul` 是/否、`choice` 单选、`score` 评分），直接输出带概率的紧凑 JSON、零散文（默认 `stdout` 直出 answers JSON，`--json` 则包裹标准单对象外壳）。仅做同模型重试、不做跨模型故障转移，避免概率校准基准中途漂移。

类型化输出只保证调用成功时的 JSON 结构合法，不能免疫「格式合法的错误判断」——调用方仍须检查退出码与预期字段，且只将 `decide` 用于可逆的排序、路由与队列初分流，不要用于推理裁决或不可逆操作。

```bash
# 一次性配置（decide.base_url 与 decide.api_key 缺省沿用顶层配置；
# 请在自己的终端执行，可用 `brain models` 查看网关支持的决策模型 ID）
brain config set decide.model <decide-model-id>

# 单条是/否速记（--noul，可重复）或单选/评分映射（-Q）
brain decide --noul "is_urgent=这条工单是否在报告线上服务中断" \
  "自 14:10 UTC 起所有用户的结账请求均返回 HTTP 502。"

brain decide -Q '{"dept":{"type":"choice","instructions":"主要归属团队","criteria":{"billing":"扣费、退款、发票","technical":"报错或功能异常"}}}' \
  "我十一月的账单被重复扣款了两次。"

# 对 tickets.tsv（工单ID<TAB>正文）做批量分流：brain 不做客户端分批。
# 先用 --dry-run 零网络、零费用核对请求形状，再在 Shell 中逐行调用：
cat <<'EOF' > intent.json
{"intent":{"type":"choice","instructions":"这条工单的主要意图是什么",
  "criteria":{"billing":"扣费、退款、发票疑问","bug":"报错或结果异常","howto":"操作或配置咨询"}}}
EOF

brain decide --dry-run -Q @intent.json "示例工单正文"

while IFS=$'\t' read -r id text; do
  printf '%s\t' "$id"
  brain decide -q -Q @intent.json "$text" </dev/null | jq -r '.intent.choice'
done < tickets.tsv
# `</dev/null` 用于断开循环继承的文件 stdin，防止 brain 把剩余行当作管道输入一次性读入 state
```

### 图像生成与编辑：brain draw

`brain draw` 需要兼容 Gemini 原生（`:generateContent`）或 OpenAI Images（`/v1/images/generations` 与 `/v1/images/edits`）协议的端点。

每次调用生成一张图片，原子写入磁盘（优先当前工作目录，不可写时退回系统临时目录），`stdout` 只打印一行保存路径（加 `--json` 则输出标准单对象）。协议按模型名推断（名字含 `gemini` 走 Gemini 原生，其余走 OpenAI Images；可用 `draw.type` 覆盖）。`--aspect` 与 `--res` 按协议各自翻译，`-i <本地文件>` 切入参考图编辑模式，`--extra-body` 透传厂商私有字段。生图接口按张计费，`draw` **不做自动重试**。

```bash
# 一次性配置（draw.base_url 与 draw.api_key 缺省沿用顶层配置）
brain config set draw.model <image-model-id>

brain draw --aspect 16:9 --res 1K "三个服务通过事件总线通信的极简技术示意图，干净矢量风格"
brain draw -i sketch.png "把这张线框草图转成干净的扁平矢量插画"
brain draw --dry-run --aspect 1:1 --res 2K "单色命令行工具图标"
```

## 常见问题

**为什么同一个别名在 `ask` 与 `compare` / `council` 里行为不同？**
在 `ask` 里，别名是**故障转移链**：优先调第一个模型，在尚未输出正文前失败才切下一个。在 `compare` 和 `council` 里，别名是**模型组快捷方式**：展开为列表中的全部模型，各自占一路或一席，且只做同模型重试——如果中途静默换成别的模型，「谁说了什么」就失真了。

**为什么 `brain` 不内置一个裁判模型帮我汇总 `compare` 或 `council`？**
内置裁判只是再套一层模型替你下结论，多一层转述就多一次幻觉或抹平少数派关键异议的风险。`brain` 原样返回各路发言（支持用 `--blind` 隐去厂牌名），方便你或宿主 Agent 直接核对共识点与断层线。

**`brain` 看不到我的仓库和对话记录，材料该怎么喂给它？**
用 `-f` 附带文件（可多次指定）、`-i` 附带图片，或用管道传入命令输出（如 `git diff | brain compare ...`）。具体问题和指令请写在命令参数或 `-s` 里，不要塞进 `-f` 附件（附件会被声明为参考数据）。发送前可用 `--dry-run` 在本地核对组装结果，切勿附带密钥或凭据。

**怎么混用多个不同端点？**
单份 `config.yaml` 的顶层配置指向一个 `base_url`（`decide.base_url` 和 `draw.base_url` 可单独覆盖）。需要跨多个独立网关调模型时，可以在前面挡一层聚合网关，或者按次通过环境变量 `BRAIN_CONFIG=/path/to/other.yaml`（或 `BRAIN_BASE_URL` / `BRAIN_API_KEY`）切换。

## 版本状态

当前版本：**v0.14.1**（提供 macOS、Linux、Windows 的 `amd64` / `arm64` Blood slim ~1 MB 原生二进制与技能薄垫片按需引导；纯 Go 历史版本封存于 [`archive/golang`](https://github.com/icheer/brain-cli/tree/archive/golang) 分支）。发布记录与安装包见 [GitHub Releases](https://github.com/icheer/brain-cli/releases)，架构决策见 [DESIGN.md](DESIGN.md) 第 0 节，里程碑历史（M0–M13）见第 7 节。

## 灵感来源

`brain` 的核心方法论——同一个问题发给多个异构模型，互为第二意见、交叉验证——来自黄仁勋（Jensen Huang）分享的日常用法：

> "This is no different than getting three opinions. Three doctors' opinions. I do the same thing. I ask the same question of multiple AIs. And I ask them to compare each other's notes and then give me the best of all the answers. And so I think that process of critiquing, criticizing the answers enhances cognitive skills."
>
> 「这与征求三种意见没有区别——三位医生的意见。我做的是同样的事：向多个 AI 提出同一个问题，让它们互相比较彼此的回答，然后给我所有答案里最好的那个。而这种批判、点评答案的过程，本身就在增强认知能力。」
>
> —— 黄仁勋，CNN《Fareed Zakaria GPS》访谈，2025-07-13（[CNN](https://www.cnn.com/2025/07/13/world/video/gps0713-nvidia-us-china-ai) · [报道](https://www.businessinsider.com/ai-will-redefine-jobs-not-replace-them-nvidia-ceo-huang-2025-7)）

同月他在北京链博会接受采访，被问到「是否使用 DeepSeek」时，点名自己几乎同时在使用 OpenAI、Gemini Pro、Claude 与 Perplexity 四个工具，并称多 AI 互证未来会成为一种安全机制——不同的 AI 之间形成冗余、平衡与交叉验证。

`brain compare`（同题并发、首答互不可见）与 `brain council`（串行交锋、逐轮互评）正是把这套做法工程化为一条命令——跨厂商调用不同模型，裁决永远由你做。

> 作者也谨在此向黄仁勋本人致以个人的敬意与支持。从硅谷一家 Denny's 餐馆的卡座起步，他把一家游戏显卡公司带到了 AI 时代的中心。近来纵有风波，瑕不掩瑜——他对技术的诚实、对开发社区的慷慨，以及脱下标志性皮衣、换上唐装站上北京舞台时对中国展现的尊重与善意，始终散发着人格的光辉。愿他继续把 AI 带向普惠。
>
> —— icheer，2026-11

## 友情社区

- [LINUX DO (`linux.do`)](https://linux.do/) — 新的理想型社区
- [V2EX (`v2ex.com`)](https://www.v2ex.com/) — Way to explore.

## 参与贡献

欢迎提交 PR：问题请带上可复现的最小命令与期望行为；修 bug 请附回归测试（修前失败、修后通过），行为变更请同步更新 [DESIGN.md](DESIGN.md) 与 [skills/brain/SKILL.md](skills/brain/SKILL.md)。

## 许可证

MIT — 见 [LICENSE](LICENSE)。
