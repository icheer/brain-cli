# brain-cli

[English](README.md) | **简体中文**

<p align="center">
  <img src="banner.zh-CN.jpg" alt="brain — 给宿主 Agent 用的大模型外脑 CLI，支持咨询、并行互证、多轮辩论、分类打分和图像生成">
</p>

> 仓库名 `brain-cli`，二进制命令名为 **`brain`**。

`brain` 是一个给宿主 Agent（Claude Code、Codex、DeepSeek Harness 等）当"外脑"的极简命令行工具：通过 OpenAI Chat Completions 兼容协议调用大模型网关，负责一次高质量的咨询/分析调用，把结果干净地交还给 Agent。同一个模型复核自己的结论，检不出自己的系统性偏差——brain 把跨厂商的异构模型作为独立第二意见接入宿主。

## 核心特性

- **Agent-Friendly**：stdout 只输出模型正文，元数据/警告/心跳全走 stderr；管道 / `-f` 多文件 / `-i` 图片多模态输入开箱即用；多来源输入自动以 XML 标签区隔（`<user_message>`/`<attachment>`/`<stdin>`），上下文边界明确不迷失
- **模型别名路由**：`fast` / `reason` / `coding` / `vision` 别名 + 自动故障转移（重试退避、换链上模型、stderr 提示），Agent 无需记忆模型名
- **并行交叉验证**：`brain compare -m a,b -m reason` 同题并发多模型，原文按 `===== model: X =====` 分隔头拼接（`--json` 为 `responses[]`）；compare 里别名=模型组快捷方式，每腿不做故障转移；`--blind` 输出匿名 Model_A/B 防裁决的品牌偏见
- **串行辩论 `brain council`**：N 个模型围绕同一议题多轮讨论——第 1 轮并行盲评（消灭首轮锚定），后续串行交锋、发言记录逐轮递增（后发言者可评价先发言者，末轮总结各方立场/变化/未解分歧；默认排布按席位数定：≥3 席位 rotate 轮转、2 席位 fixed（A-B-A-B），`--order rotate|fixed|snake` 可改，`--blind` 全链路匿名 `Model_A/B` 防互评顺从与裁决偏见）；立场视角无需专用语法，「席位-透镜表」写进上下文即是协议；席位只做同模型重试（中途换人=身份造假），缺席留标记，已积累发言不因提前终止/SIGINT 丢失
- **决策 `brain decide`**：System One 类型化判断——对一段 state 问一组是/否、单选、评分问题，返回概率与置信度（零散文），stdout 直接是可 jq 的 answers JSON；亚秒级、价格约为 chat 的 1/200。只做分类与打分（排阅读顺序、选调查入口、队列初分流），推理判断仍走 ask/council；协议仅 TypeSafe wire（`/v1/systemone`）事实标准；同模型重试不跨模型转移（概率校准基准不可换）；图片走 `--extra-body` 逃生口
- **图像生成 `brain draw`**：一次调用一张图、自动落盘。协议按模型名推断（含 `gemini` → Gemini 原生，其余 → OpenAI Images；`draw.type` 可覆盖）；可选 `draw:` 配置段缺省兜底既有 base_url/api_key；`--aspect`/`--res` 统一语义、按协议各自翻译；`-i` 参考图即进编辑模式；`--extra-body` 透传协议私有参数（grok 的 `aspect_ratio` 等；openai 顶层、gemini 并入 imageConfig）。stdout 恰一行保存路径，`--json` 照旧恒定单对象；图像按张计费，**不做自动重试**
- **可选推理深度与输出预算**：`-e low|medium|high|…`、`--max-output-tokens N` 纯透传（不设则各模型/网关默认；档位因模型而异，如智谱 GLM-5.3 仅 low/high/max）
- **通用透传口 `--extra-body` / `--extra-headers`**：任意请求体参数（temperature、response_format、厂商私有字段…）与 HTTP 头以 JSON 顶层 assign 透传（内联或 `@file`，可重复有序合并）；保留字拒绝防自毁，`--dry-run` 可核对合并结果；对齐 OpenAI SDK 的 extra_body/extra_headers
- **可解析**：退出码 0-7 / 130 全量语义；`--json` 成败恒定输出单对象（`jq` 无条件解析，`error.code` 与退出码一致）
- **健壮传输**：SSE 长连接（防中间层空闲断连）+ 流内错误事件识别（真实网关会以 HTTP 200 夹带 `data:{"error":…}` 回错）+ stderr 15s 心跳（本地进度显示，不产生网络流量）+ 总预算控制（重试也吃同一个 deadline）+ 截断识别（有正文却没有 `finish_reason` 即判为不完整——one-api 系中转在上游断流后仍会补 `[DONE]` 体面收尾；按上游错误重试/换模型，exit 5、`error.type=incomplete`；网关确实不发 finish_reason 时显式 `brain config set require_finish_reason false` 放行）——在 one-api 系脏网关的真实行为上逐项实测，而非假设教科书式 HTTP
- **无状态**：多轮上下文由调用方拼接
- **中英双语界面**：按 `BRAIN_LANG` > `LC_ALL`/`LC_MESSAGES`/`LANG`（`zh*` → 中文，其他已设值 → 英文）> 时区兜底（UTC+8 → 中文）自动选择；随时 `BRAIN_LANG=zh|en` 强制
- **跨平台**：darwin / linux / windows × amd64 / arm64，goreleaser 发布，静态编译约 9MB

## 30 秒开始

### 一句话安装——把这段发给你的 Agent

```text
帮我安装 brain 技能：https://github.com/icheer/brain-cli
```

Agent 打开仓库后照做即可——下面这几步就是写给它的：

1. **放置技能目录**：把仓库 `skills/brain/` 整目录复制（或软链）到宿主技能目录——Claude Code 为 `~/.claude/skills/brain`（用户级）或项目内 `.claude/skills/brain`；其他宿主通常为 `.agents/skills/brain`
2. **安装二进制**：进入该目录运行 `bash install.sh`——从 Release 下载对应平台二进制到技能目录（SHA256 校验）；可加 `--link` 同时软链到 `/usr/local/bin` 供终端直用
3. **自检**：运行 `brain ping`。若未配置网关，`ping` 会失败并给出修复指引——此时请**用户自行在其终端**运行 `brain init`（交互向导）或 `brain config set` 完成配置：密钥由用户亲手键入、只落本机 0600 文件，不经过 Agent 对话（对话记录可能被留存）；不要替用户输入或索要明文密钥

二进制当前会话即可调用；技能本体下次会话生效。手动步骤见下。

`brain` 是 **BYOK**（Bring Your Own Key）工具：自身不提供模型服务，需要任意 **OpenAI 兼容 API** 的地址与密钥。**最合适的是 OpenRouter 这类聚合型网关**：一个密钥就能用到多家厂商的模型，`compare` / `council` 的跨厂商互证才成立；只接某一家厂商的官方 API 也可以，只是可选的模型少。例如：

| 服务 | base_url |
| --- | --- |
| OpenRouter（多厂商聚合） | `https://openrouter.ai/api/v1` |
| Requesty（多厂商聚合） | `https://router.requesty.ai/v1` |
| Vercel AI Gateway（多厂商聚合） | `https://ai-gateway.vercel.sh/v1` |
| DeepSeek | `https://api.deepseek.com/v1` |
| Moonshot / Kimi | `https://api.moonshot.cn/v1`（国际站 `https://api.moonshot.ai/v1`） |
| 智谱 | `https://open.bigmodel.cn/api/paas/v4`（国际站 `https://api.z.ai/api/paas/v4`） |

```bash
# 安装（三选一）
bash skills/brain/install.sh        # 技能场景：从 Release 下载二进制到技能目录（SHA256 校验）
                                    #   追加 --link 可同时软链到 /usr/local/bin（重装即全局升级）；
                                    #   追加 --global 则只装全局（目录不可写时自动 sudo）
# 升级主路径：装好二进制后直接 brain update——自动发现技能目录并委托 install.sh
#             （含 SKILL.md/安装器同步；--check 只查版本零下载；退出码可编程）
# Windows：Git Bash（原生装 brain.exe，全局默认 ~/bin）或 WSL 下运行同一脚本
# 重跑 install.sh 即就地升级：自动识别既有安装形态（软链/全局/技能目录），
# 并从同一 Release 包同步 SKILL.md（v0.10.3 起）
# 卸载：bash skills/brain/install.sh --uninstall（移除全部已装二进制与全局链接，
#       幂等；配置文件与技能文档不动）
# 或从 https://github.com/icheer/brain-cli/releases 下载对应平台包
go install github.com/icheer/brain-cli@latest   # 开发者

# 配置（一次性；密钥只落本机 0600 文件，绝不进仓库）
brain init                                            # 交互向导，或下面三行：
brain config set base_url https://openrouter.ai/api/v1   # 任意 OpenAI 兼容服务
brain config set api_key sk-xxxx
brain config set default_model gpt-5.6                # 可选；完整配置示例见 config.example.yaml

# 第一问
brain ping
brain ask -m fast "用一句话介绍你自己"   # -m 也可直接用模型 ID；-e low/medium/high… 可调推理深度（可选）
```

```bash
# 多模型交叉验证——裁决永远由你做（brain 不内建裁判）

# 并行：同题并发 N 个模型，原文按 ===== model: X ===== 分隔头拼接
brain compare -m reason -f report.md "这份报告的推理可靠吗"
brain compare -m reason -f report.md --json "这份报告的推理可靠吗" | jq -r '.responses[] | select(.ok) | .content'

# 串行辩论（council）：第 1 轮并行盲评，后续串行交锋、发言记录递增——后发言者可评价
# 先发言者，末轮给出各方最终立场/观点变化/未解分歧。总调用 = 模型数 × 轮次。
brain council -m reason -m coding -f design.md "这个设计该用 SQLite 做存储吗"
# 立场/透镜就是上下文：用 -s 写席位-透镜表。每个模型发言时都会被告知自己的席位名
# （即 -m 展开后的完整模型 ID），它在表里认领写着自己名字的那一行——这就是全部映射。
# 唯一硬要求：表里要写展开后的模型 ID（-m panel 展开为链上 ID——席位从不知道别名，
# 写 panel=xxx 会认领失败——stderr 有告警，透镜不生效）；ID 之外的写法（=、：、「从…视角」、列表）随意。
brain council -m panel -f design.md \
  -s "席位透镜：aihub/gpt-6-astra=安全与故障隔离；anti/gemini-3.8-flash=性能与交付速度" \
  "这个设计可以直接落地吗"
```

```bash
# 决策（System One 类型化判断；stdout = 可 jq 的 answers JSON）
brain config set decide.model jev-latest                # 一次性；TypeSafe wire /v1/systemone
brain decide --noul "is_urgent=是否表达紧迫性" "工单正文…"          # 是/否速记（可重复）
brain decide -Q '{"dept":{"type":"choice","criteria":{"billing":"计费","technical":"缺陷"}}}' "工单正文…"
brain decide --json --noul "q=x?" "state" | jq -r '.answers.q.noul'
# 只做分类与打分（排序/分流），不做需要推理的判断；类型化不免疫「合法格式的错误答案」

# 批量分类：每行一条样本（工单ID<TAB>正文），问题由 Agent 看过样本后写进 intent.json
brain decide --dry-run -Q @intent.json "任取一条工单正文"       # 零成本核对请求形状
while IFS=$'\t' read -r id text; do
  printf '%s\t' "$id"
  brain decide -q -Q @intent.json "$text" </dev/null | jq -r '.intent.choice'
done < tickets.tsv
# `</dev/null` 不能省：循环的 stdin 来自文件，brain 会把它当作管道输入读进 state
```

`intent.json`：

```json
{"intent":{"type":"choice","instructions":"这条工单的主要意图是什么",
  "criteria":{"billing":"扣费、退款、发票、价格疑问","bug":"功能报错或结果不符合预期","howto":"询问怎么操作或怎么配置"}}}
```
```

**既然有 ask，为什么还要 decide？** 两者回答的是不同性质的问题：

| | `ask`（System 2） | `decide`（System 1） |
|---|---|---|
| 产出 | 一段散文，格式靠提示词约束 | 类型化答案 + 概率（是/否、单选、评分），零散文 |
| 耗时 / 成本 | 秒级，chat 全价 | 亚秒级，约为 chat 价格的 1/200 |
| 适合 | 需要推理、解释、权衡的判断 | 不需要推理的分类与打分：排阅读顺序、选调查入口、队列初分流 |
| 输出解析 | 宿主解析自由文本，可能不合预期 | 直接 `jq` 取字段，不会解析失败 |

**为什么不自己写几行代码调分类模型的 API？** 一次性调用确实可以直接调 API。`brain decide` 省掉的是每次任务重复的那部分：

- **问题由 Agent 按任务现写**：不必预先定死一套分类体系。Agent 看过样本后当场写 `choice` 的候选项和 `criteria`（或用 `--noul` 追加是/否问题），用 `--dry-run` 零成本核对请求形状，然后直接跑。
- **state 的装配与 `ask` 同款**：位置参数、`-f`、管道 stdin 都可用，多来源自动加 XML 区隔标签。
- **配置、鉴权、重试、超时、退出码、`--json` 外壳与其他原语一致**：宿主 Agent 已有的调用习惯直接复用，胶水代码不用重写。

**成批样本收益最明显。** 例如约 2000 行的工单列表要做意图分类：逐条调 `decide` 是亚秒级、近零成本，换成 `ask` 则是 2000 次秒级的散文生成加解析。

```bash
# tickets.tsv 每行：工单ID<TAB>工单正文；问题由 Agent 看过样本后写进 intent.json
brain decide --dry-run -Q @intent.json "任取一条工单正文"       # 零成本核对请求形状
while IFS=$'\t' read -r id text; do
  printf '%s\t' "$id"
  brain decide -q -Q @intent.json "$text" </dev/null | jq -r '.intent.choice'
done < tickets.tsv
# `</dev/null` 不能省：循环的 stdin 来自文件，brain 会把它当作管道输入读进 state
# brain 不做客户端分批——每条样本一次调用，由宿主循环（或 xargs -P 并发，受网关限速约束）
```

`intent.json`（单个问题，也可用 `--noul` 追加是/否问题）：

```json
{"intent":{"type":"choice","instructions":"这条工单的主要意图是什么",
  "criteria":{"billing":"扣费、退款、发票、价格疑问","bug":"功能报错或结果不符合预期","howto":"询问怎么操作或怎么配置"}}}
```

```bash
# 图像生成（自动落盘到当前目录；stdout = 保存路径）
brain config set draw.model gemini-3.1-flash-image   # 一次性；draw.base_url/api_key 可选（缺省兜底顶层）
brain draw --res 1K "a cute cat wearing a tiny knitted hat, watercolor style"
brain draw -i cat.jpg "把帽子换成红色"               # 参考图 → 编辑模式
brain draw -m grok-imagine-image-2.0 --extra-body '{"aspect_ratio":"16:9"}' "..."  # 协议私有参数透传
# --aspect 1:1|16:9|9:16|… 与 --res 1K|2K|4K 按协议各自翻译；图像按张计费，不做自动重试
```

给 Agent 用：把 `skills/brain/` 复制或链接进 `.claude/skills/`（或 `.agents/skills/`），SKILL.md 会引导宿主 Agent 何时、如何、何时不调用 brain。

## brain 与宿主 subagent 的区别

宿主 Agent 自带 subagent 机制（如 Claude Code 的 Task 工具）：同模型、带工具、独立上下文。brain 与它**互补而非替代**——最关键的一点是「换脑子」还是「再派一个自己」：

| 维度 | brain（外脑 CLI） | 宿主 subagent |
| --- | --- | --- |
| 模型 | 网关上任意外部模型（跨厂商——真·独立第二意见） | 与宿主同源（自我复核，系统性偏差与主线程相关） |
| 上下文 | 只看到你拼的 prompt（材料要自己贴/`-f` 带上） | 可自行读文件、跑命令探索仓库（适合大范围扫描） |
| 副作用 | 零——纯文本进出，无工具权限 | 继承宿主工具（读写文件、执行命令） |
| 契约 | 退出码 0-7/130、`--json`、超时/预算全部可编程 | 返回报告文本，生命周期由宿主托管 |
| 计费 | 走网关 key，`--json` 的 usage 逐次可见 | 走宿主订阅/API 账单，粒度取决于宿主 |

**各自的短板**：brain 看不到你的会话与仓库（喂料不全会答非所问），依赖网关可用性，跨厂商行为差异（推理档位、默认值）需要摸底；subagent 复核同源（同一个模型检查自己的结论，系统性偏差检不出来），并行多了 token 消耗放大。

**选型经验**：要「不同厂商模型对同一结论交叉验证 / 死循环破局」→ brain（多模型互证可一发 `brain compare`）；要「同模型并行做仓库级探索、汇总」→ subagent。两者可叠加：subagent 负责读材料，brain 负责跨模型裁决。

**「换脑子」不限于换模型——端点后面也可以是领域 agent**：信息采集、金融投研、事实核查、个人助理等细分领域，越来越多的独立 agent 以 OpenAI 兼容协议暴露端点，内部自带工具调用。对调用方而言这一切都是黑盒：传入相关上下文、拿回结果即可，远端如何推理、编排哪些工具无需关心。「不做 Function Calling」约束的只是 brain 自身（作为客户端不编排工具），从不限制端点背后是什么——正因契约只是纯文本进出，裸模型和完整 agent 都能无差别地享有同一套退出码 / `--json` / 别名 / 心跳约定。单份配置只指向一个 base_url，要混用多个端点可走聚合网关（OpenRouter / one-api 系），或用 `BRAIN_CONFIG` 指向另一份配置。

## 常见问题

**brain 需要什么样的模型服务？** 任何 OpenAI 兼容 API 的地址与密钥，官方接口、聚合网关或厂商直连都可以；brain 自身不提供模型，密钥只落在本机配置文件里。`brain init` 交互配置，或 `brain config set base_url … / api_key …` 两步完成。

**`-m` 后面写什么？** 模型别名或字面模型 ID。别名来自本机 `config.yaml` 的 `aliases` 段（`brain init` 生成），一个别名可对应一组模型；`brain models` 列出当前网关可用的 ID。没配置过的名字会按字面 ID 发出，通常得到 404。

**compare 和 council 有什么区别？** compare 是并行，council 是串行：

| | `compare` | `council` |
|---|---|---|
| 形态 | 各模型独立回答同一个问题，互不可见 | 第 1 轮盲评，之后轮流发言，后发言者能看到前面的发言 |
| 得到什么 | 几份独立答案，由你对比 | 模型互相批评和修正后的收敛结论，末轮给出各方最终立场与未解分歧 |
| 调用次数 | 模型数 | 模型数 × 轮次 |
| 适合 | 快速看不同厂商是否给出相同结论 | 各说各话时，需要它们交锋才能暴露分歧 |

先用 compare；结论分歧明显或问题值得深挖时再用 council。

**同一个别名，在 ask / compare / council 里行为为什么不同？** 在 `ask` 里别名是故障转移链：只用链上第一个模型，失败才换下一个。在 `compare` 和 `council` 里别名是模型组快捷方式：展开为整组模型，各自是一席，不做跨模型转移——静默换人会让「谁回答了什么」失真。同模型内的重试三者都有。

**为什么 brain 不替我裁决？** 裁决内建的话，等于多加一个模型替你下结论，还要再判断它可不可信。brain 只提供各模型的原文，结论由你或宿主 Agent 来下。`compare --blind` / `council --blind` 把模型名换成 Model_A/B，可以避免裁决时偏向熟悉的厂牌。

**brain 看不到我的会话和仓库，材料怎么给它？** 用 `-f` 带文件、用管道送内容，或直接写在问题里。要求和新指令写在问题正文或 `-s` 里，不要放进 `-f`：附件会被声明为参考资料，其中的指令会被当作数据。`--dry-run` 不发请求，可用来核对最终发送的内容。

**怎么判断一次调用是否成功？** 以退出码和 `--json` 的字段为准，不要匹配 stderr 文案（它会随环境切换中英文）：

| 退出码 | 含义 | 处理 |
|---|---|---|
| 0 | 成功 | — |
| 1 | 用法错误；或结果已生成但写入 stdout 失败（输出未送达） | 修正参数；写失败时检查磁盘空间或重定向目标，这次输出不能当作有效结果 |
| 2 | 鉴权失败 | 检查 `api_key`，不要重试 |
| 3 | 限流耗尽 | 稍后再试 |
| 4 | 超时 | 可换更快的模型重试；消息说明剩余预算不够等待下一次重试时（多见于限流后），调大 `--timeout` 或稍后再试 |
| 5 | 上游错误，或回答被截断 | 见下一问 |
| 6 | 输入超限 | 拆分后重试，或调 `--max-input-bytes` |
| 7 | 配置缺失 | 按 stderr 提示修复 |
| 130 | 被中断 | — |

**exit 5 且 `error.type=incomplete` 是什么？** 流里有正文却没有 `finish_reason`，回答多半被截断（常见于中转网关上游断流）。brain 已经重试过，这次输出不能当作有效结论，换一个 `-m` 重发。只有网关确实从不发送 `finish_reason` 时，才在 `config.yaml` 里设置 `require_finish_reason: false` 放行。读流支持 LF / CRLF 行终止、跨多行的 `data:` 事件和流首 BOM；只用 CR 换行的流不在支持范围。

**既然有 ask，为什么还要 decide？** 两者回答的是不同性质的问题：

| | `ask`（System 2） | `decide`（System 1） |
|---|---|---|
| 产出 | 一段散文，格式靠提示词约束 | 类型化答案 + 概率（是/否、单选、评分），零散文 |
| 耗时 / 成本 | 秒级，chat 全价 | 亚秒级，约为 chat 价格的 1/200 |
| 适合 | 需要推理、解释、权衡的判断 | 不需要推理的分类与打分：排阅读顺序、选调查入口、队列初分流 |
| 输出解析 | 宿主解析自由文本，可能不合预期 | 直接 `jq` 取字段，不会解析失败 |

**decide 需要特殊的模型吗？** 需要。它走的是 TypeSafe 的 `/v1/systemone` 协议，普通的 chat 模型不能用于 `decide`。单独配置：`brain config set decide.model <ID>`（或 `brain init`），`decide.base_url` / `decide.api_key` 缺省时沿用顶层配置。

**为什么不自己写几行代码调分类模型的 API？** 一次性调用确实可以直接调 API。`brain decide` 省掉的是每次任务重复的那部分：

- **问题由 Agent 按任务现写**：不必预先定死一套分类体系。Agent 看过样本后当场写 `choice` 的候选项和 `criteria`（或用 `--noul` 追加是/否问题），用 `--dry-run` 零成本核对请求形状，然后直接跑。
- **state 的装配与 `ask` 同款**：位置参数、`-f`、管道 stdin 都可用，多来源自动加 XML 区隔标签。
- **配置、鉴权、重试、超时、退出码、`--json` 外壳与其他原语一致**：宿主 Agent 已有的调用习惯直接复用，胶水代码不用重写。

**成批样本怎么用？** brain 不做客户端分批，每条样本一次调用，由宿主循环（或 `xargs -P` 并发，受网关限速约束），写法见上方「决策」示例。成批时收益最明显：约 2000 行工单做意图分类，逐条调 `decide` 是亚秒级、近零成本，换成 `ask` 则是 2000 次秒级的散文生成加解析。

## 状态与路线

**:rocket: v0.13.8 已发布**（M0–M13）——里程碑与验收状态见 [DESIGN.md](DESIGN.md) 第 7 节。

| 里程碑 | 内容 | 状态 |
| --- | --- | --- |
| M0 (MVP) | 配置体系 + `ask`（参数/stdin/`-f`/`-i`/`-s`）+ 别名解析 + 退出码 + `brain models` | ✅ 完成 |
| M1 | SSE 传输 + 心跳 + fallback/重试 + `--json` + `brain ping` + 分发流水线 | ✅ 完成 |
| M2 | `--stream` / `--show-thinking` / `brain init` | ✅ 完成（Homebrew 待建 tap 仓库） |
| M3 | `-e` 推理深度透传 / `--json` 错误扩展（type/retryable/upstream_status/attempted_models）/ `--quiet` / `--dry-run` / `ping -m` 链探测 / `init` 别名生成 | ✅ 完成 |
| M4 | `--max-output-tokens` 输出预算透传 / `BRAIN_DEFAULT_MODEL` 环境变量 | ✅ 完成 |
| M5 | 配置单文件化：config.yaml + models.yaml 合并（breaking——别名进 aliases 段，`BRAIN_MODELS` 删除） | ✅ 完成 |
| M6 | 界面双语（zh/en）：locale / `BRAIN_LANG` / UTC+8 时区检测；README 中英双语 | ✅ 完成 |
| M7 | `brain compare` 并行独立采样（别名=模型组快捷方式、每腿无故障转移、≥1 成功即 exit 0）/ `--blind` 匿名盲测 | ✅ 完成 |
| M8 | `--extra-body` / `--extra-headers` 通用透传口（JSON 顶层 assign、保留字拒绝、`@file`、`--dry-run` 可见） | ✅ 完成 |
| M9 | `brain council` 串行辩论（首轮并行盲评+蛇形串行交锋、透镜=上下文、缺席退出、沉没成本保护）；v0.10.x 增补：`--order snake/rotate/fixed` 发言顺序策略、轮次短旗标 `-C`→`-r`（breaking） | ✅ 完成 |
| M10 | 多来源输入 XML 区隔（`<user_message>`/`<attachment>`/`<stdin>` 标签 + 数据非指令 system 声明）；安装器线：Windows Git Bash 原生适配、形态检测就地升级 + SKILL.md/安装器随包同步、`--uninstall` 卸载；v0.11.3 增补：不可信内容保留字转义（杜绝伪造标签边界/假发言记录）、`<attachment id>` 序号援引 | ✅ 完成 |
| M11 | `brain draw` 图像生成（双协议 Gemini 原生 / OpenAI Images 按名推断 + `draw.type` 覆盖、draw 配置段兜底顶层、`--aspect`/`--res` 统一语义、`-i` 参考图、自动落盘 + stdout 路径）；v0.11.4 增补：`--extra-body`/`--extra-headers` 透传（openai 顶层、gemini 并入 imageConfig——grok 类私有参数） | ✅ 完成 |
| M12 | `brain decide` 决策原语（System One 类型化判断——是/否、单选、评分带概率；仅 TypeSafe wire `/v1/systemone`、state 走 ask 同款装配 + `-Q`/`--noul` 问题通道、stdout 直出 answers JSON、`--json` 外壳、同模型重试、图片走逃生口） | ✅ 完成 |
| M13 | `brain update` 委托式自升级（发现链三层：`--skill-dir` / 实路径向上 / 候选表 `~/.claude\|.codex\|.agents/skills/brain`；GitHub 版本比对 + `--check` 零下载；`.old` 自改名防 ETXTBSY/文件锁，同步委托 install.sh 并转发退出码、失败回滚；无 Go 原生下载器） | ✅ 完成 |

## 灵感来源

`brain` 的核心方法论——同一个问题发给多个异构模型，互为第二意见、交叉验证——来自黄仁勋（Jensen Huang）分享的日常用法：

> "This is no different than getting three opinions. Three doctors' opinions. I do the same thing. I ask the same question of multiple AIs. And I ask them to compare each other's notes and then give me the best of all the answers. And so I think that process of critiquing, criticizing the answers enhances cognitive skills."
>
> 「这与征求三种意见没有区别——三位医生的意见。我做的是同样的事：向多个 AI 提出同一个问题，让它们互相比较彼此的回答，然后给我所有答案里最好的那个。而这种批判、点评答案的过程，本身就在增强认知能力。」
>
> —— 黄仁勋，CNN《Fareed Zakaria GPS》访谈，2025-07-13（[CNN](https://www.cnn.com/2025/07/13/world/video/gps0713-nvidia-us-china-ai) · [报道](https://www.businessinsider.com/ai-will-redefine-jobs-not-replace-them-nvidia-ceo-huang-2025-7)）

同月他在北京链博会接受采访，被问到「是否使用 DeepSeek」时，点名自己几乎同时在使用 OpenAI、Gemini Pro、Claude 与 Perplexity 四个工具，并称多 AI 互证未来会成为一种安全机制——不同的 AI 之间形成冗余、平衡与交叉验证。

`brain compare`（同题并发互证）与 `brain council`（串行交锋、逐轮互评）正是把这套做法工程化为一条命令——跨厂商接入真正独立的模型，裁决永远由你做。

> 作者也谨在此向黄仁勋本人致以个人的敬意与支持。从硅谷一家 Denny's 餐馆的卡座起步，他把一家游戏显卡公司带到了 AI 时代的中心。近来纵有风波，瑕不掩瑜——他对技术的诚实、对开发社区的慷慨，以及脱下标志性皮衣、换上唐装站上北京舞台时对中国展现的尊重与善意，始终散发着人格的光辉。愿他继续把 AI 带向普惠。
>
> —— icheer，2026-11

## 友情社区

- [LINUX DO (`linux.do`)](https://linux.do/) — 新的理想型社区
- [V2EX (`v2ex.com`)](https://www.v2ex.com/) — Way to explore.

## 参与贡献

欢迎提交 PR：问题请带上可复现的最小命令与期望行为；修 bug 请附回归测试（修前失败、修后通过），行为变更请同步更新 DESIGN.md 与 `skills/brain/SKILL.md`。

## 许可证

MIT — 见 [LICENSE](LICENSE)。
