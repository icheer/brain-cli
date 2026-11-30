---
name: brain
description: "大模型网关外脑 CLI（Cross-vendor LLM side-brain: ask / compare / council / decide / draw）。当需要跨厂商独立第二意见、复杂推理交叉验证、高风险代码/架构审查、图表截图视觉解析、陷入死循环破局、多模型并行比对（compare）或串行交锋辩论（council）、未读材料廉价类型化分类评分（decide：是/否、单选、打分）、或文生图/参考图改图（draw）时调用。Use for independent cross-model verification, code/design review, multi-model debate, fast typed triage/scoring, or image generation/editing. 简单事实查询、宿主自身能直接完成的常规读写/编码任务、短时间连续高频调用不要使用（每次调用均产生网关费用）。"
---

# brain — 外脑咨询

`brain` 通过网关调用其他厂商的大模型，给宿主 Agent 提供独立视角。它是无状态的：多轮上下文由你自己拼接。

## 第 0 步：安装（仅首次）

技能目录不带二进制（Go + TLS 下限约 6.4MB，按需下载更合适）。若 `brain` 不在 PATH，在**本技能目录**（即本 `SKILL.md` 所在目录，如 `~/.claude/skills/brain` 或 `.agents/skills/brain`）运行：

```bash
bash ~/.claude/skills/brain/install.sh --link   # 或实际技能目录路径（如 .agents/skills/brain/install.sh）
# --link 在技能目录 bin/ 安装二进制并软链到全局目录（重装即全局升级）；也可只装技能目录（不带参数）或 --global
```

Windows 宿主在 Git Bash（Claude Code 的 Windows shell 自带）或 WSL 下运行同一脚本；安装器按平台自动装 `brain.exe`（Git Bash 下全局默认 `~/bin`）。

**升级**：装好二进制后 `brain update` 即可——自动发现技能目录（实路径向上/`~/.claude|~/.codex|~/.agents/skills/brain` 候选）并委托本目录 install.sh 升级（`--check` 只查版本零下载；退出码转发，失败自动回滚）。手动重跑 install.sh 依然有效：自动识别既有安装形态（全局软链 / 全局二进制 / 双副本 / 仅技能目录）按同模式升级，并同步包内 SKILL.md（v0.10.3 起）与安装器自身（v0.10.5 起原子自更新，新逻辑下次运行生效），三者与二进制同版本出厂。v0.10.5 之前的存量安装器没有这些逻辑：先手动重新复制一次 `skills/brain/` 整目录，此后重跑 install.sh 即保持同步。旧副本会缺新命令的说明（真实案例：宿主在过期副本里 grep 不到 council 章节，只能凭 `--help` 摸黑发起）。

**卸载**：`bash install.sh --uninstall`——按安装形态反向拆除（全局软链/全局二进制/技能目录 bin/），幂等、零网络；配置文件（内含 api_key）与技能目录文档不动（彻底移除技能=删除整个技能目录）。

## council 速览（最复杂的子命令）

先读 `brain council --help`（拓扑/失败语义最全）；速览：

- **拓扑**：第 1 轮并行盲评（席位互不可见，消灭锚定），第 2 轮起串行交锋（默认蛇形=偶数轮反转，`--order rotate` 轮转/`fixed` 恒正序可改），末轮自动收尾（各方最终立场/观点变化/未解分歧）。stdout 按 `===== model: X | round r =====` 时间序拼接，裁决与综合留给宿主（共鸣点/断层线归纳，见工程注意）。
- **2 席特例**：蛇形对 2 席即「逐轮互换先发」——收尾红利轮流坐庄（R=2 时首位席位收尾；R≥3 时逐轮轮换），避免某个模型每轮都拿最后发言权；代价是轮边界处收尾者连开下轮。要固定「先 A 后 B」的提问-应答位次（A 提、B 驳的稳定角色分工）用 `--order fixed`，此时注意 B 每轮收尾、裁决时自我校正近因偏差。
- **量级护栏**：总调用 = 席位 × 轮次，费用超线性（第 r 轮输入含 (r-1)×N 次已积累发言）。**轮次默认 2（盲评+收尾）通常已够**，需要增量交锋才上 3，>3 罕见；席位 2-4 个常用。发起前先算这个乘积，并按 轮次×`--timeout` 量级给宿主 Bash 超时。
- **透镜**：席位-透镜表写进 `-s`（无专用语法）；每个模型发言时会被告知自己的席位名（普通模式为 `-m` 展开后的完整模型 ID，`--blind` 模式为 `Model_A/B/…`），它按名字认领表中对应行。**注意：普通模式下表里必须写展开后的模型 ID**（误写别名会触发 stderr 告警且透镜不生效；若不想查询别名展开结果，可加 `--blind` 直接写 `Model_A=...；Model_B=...`，同时消除辩手互评与你裁决时的厂牌偏见）。
- **失败语义**：席位只做同模型重试、无跨模型故障转移（中途换人=身份造假）；重试仍败记缺席并退出后续轮次（缺席在发言记录/stderr/`--json` 明示）；有效席位 <2 提前终止但已积累发言照常输出（exit 0）；SIGINT 同样输出已积累发言并以 130 退出。

## 第 1 步：自检

```bash
# 若首次安装未加 --link / --global，先把技能目录 bin 加入当前会话 PATH：
command -v brain >/dev/null 2>&1 || export PATH="$HOME/.claude/skills/brain/bin:$HOME/.codex/skills/brain/bin:$HOME/.agents/skills/brain/bin:$PATH"
brain ping    # 连通性 / 鉴权 / 默认模型 三项自检
brain ping -m reason   # 可选：逐模型探测别名链实际可用性（/v1/models 列出≠本 key 可用）
```

stdout 逐行输出 OK；按 exit code 处理失败（7=配置缺失，按 stderr 提示修复）。

注意：`-m` 别名来自本机 config.yaml 的 aliases 段（`brain init` 可生成）。未配置时 `-m fast` 等会按字面模型 ID 发出而 404——用 `brain models` 查看可用模型，改用模型 ID 直调。

## 何时调用

**调用**：
- 复杂推理结论需要交叉验证（`-m reason`）；要跨厂商多模型互证一发搞定用 `brain compare`（费用×腿数，慎用）
- 各说各话不够、需要模型间**交锋与自我修正**时用 `brain council`（串行辩论；费用随轮次超线性，一次任务 ≤1 次）
- 代码审查想要第二意见（`-m coding`）
- 图表/截图/架构图解析（`-m vision`）
- 对一批**尚未阅读**的材料做廉价结构化分类/评分（`brain decide`：是/否、单选、评分，200ms 级出概率；排阅读顺序、选调查入口、队列初分流）
- 需要生成一张图，或基于已有图片改图（`brain draw`；按张计费，节流最严）
- 尝试多种方案均失败、陷入循环，需要外部视角破局

**不调用**：
- 你自己能直接完成的任务（查文档、写普通代码、跑命令）
- 简单事实查询
- 短时间内已连续调用过（节流：一次任务内建议 ≤3 次；先消化上一次的结论再决定是否再问）

## 命令模板

```bash
# 管道日志分析
cat app.log | brain ask -m reason "找出最可疑的三处并解释原因"

# 多文件对比审查
brain ask -m coding -s "你是严格的审查员，只报最严重的问题" -f a.go -f b.go "对比两个实现的风险"

# 图片解析（本地路径或 URL，可多次）
brain ask -m vision -i chart.png "这张图的数据趋势说明什么"

# 推理深度（可选，纯透传）：深度推演/交叉验证用 -e high（更深档依模型而定，如 xhigh）；
# 快速问答/分类用 -e low。档位因模型而异——常见 low/medium/high/xhigh/max 五档，
# 智谱 GLM-5.3 仅 low/high/max 三档；设置模型不支持的档位会 400，不确定时先不设
brain ask -m reason -e high -f plan.md "推演这个方案的失效模式"

# 长输出落盘，避免塞爆上下文（按需再 Read/Grep 检索）
brain ask -m reason -f plan.md "详细推演这个方案的失效模式" > /tmp/brain-out.md

# 需要元数据（usage/latency/finish_reason/思维链）时用 --json，stdout 恒定单对象
brain ask -m reason -f plan.md --json "推演这个方案" | jq '{content, usage, finish_reason}'

# 并行交叉验证：同题并发多模型（别名=模型组快捷方式展开为整组；可混字面 ID、逗号分隔）
brain compare -m reason -m coding -f plan.md "这个方案的并发风险在哪"      # stdout 按 ===== model: X ===== 分隔头拼接
brain compare -m reason -f plan.md --json "推演这个方案" | jq -r '.responses[] | select(.ok) | .content'
brain compare -m reason --blind -f report.md "这份报告的结论可靠吗"                 # 匿名 Model_A/B，防你偏向同厂牌答案

# 串行辩论：第 1 轮并行盲评（互不可见）+ 第 2 轮蛇形交锋（末轮自动收尾）；材料照常 -f / 管道喂
brain council -m reason -m coding -f design.md "评审这份设计的并发与存储取舍"   # stdout 按 ===== model: X | round r ===== 时间序拼接
brain council -m reason -r 3 -f design.md "深挖这份架构决策的分歧"              # -r 3 在盲评与收尾之间加一轮增量交锋
brain council -m reason --json "讨论" | jq -r '.transcript[] | select(.ok) | .content'

# 立场/视角（透镜）：席位-透镜表写进 -s；普通模式用展开后的模型 ID，--blind 匿名模式直接用 Model_A/B
brain council -m m-a -m m-b -f design.md -s "席位-透镜表：m-a 从安全与边界防御视角；m-b 从性能与快速交付视角" "评审这份设计"
brain council -m reason --blind -f design.md -s "席位-透镜表：Model_A=安全与故障隔离；Model_B=性能与交付速度" "评审这份设计"

# 任意请求参数透传（temperature/top_k/response_format/厂商私有字段…）
brain ask -m reason --extra-body '{"temperature":0.3,"top_k":50}' "推演"
brain ask -m fast --extra-body '{"response_format":{"type":"json_object"}}' "输出JSON：{...}"   # 结构化输出
brain ask -m fast --extra-body @params.json "..."             # @file 免引号地狱
brain ask -m fast --extra-headers '{"X-Tenant":"a"}' "..."    # 附加 HTTP 头（User-Agent 也可覆盖）

# 决策：对一段 state 问类型化问题，stdout 直接是 answers JSON（可 jq；配好 decide.model 后即可用）
# 三种题型（可混在同一请求；问题并行隔离评估——仅限正交独立属性）：
brain decide --noul "is_urgent=该信息是否表达紧迫性" "工单正文…"        # 判断：是/否概率（--noul 速记，可重复）
brain decide -Q '{"dept":{"type":"choice","instructions":"哪个团队处理","criteria":{"billing":"计费","technical":"缺陷"}}}' "工单正文…"   # 选择：单选+全项概率分布
brain decide -Q '{"risk":{"type":"score","instructions":"严重程度","criteria":["low","medium","high"]}}' "工单正文…"   # 打分：score 0..N-1 连续值（criteria 定档）
brain decide -Q @questions.json -f evidence.log "结合附件判断"        # questions 走文件；state 走 ask 同款装配
brain decide --dry-run --noul "q=x?" "state"                   # 核对合并后 questions 与端点，零成本
brain decide --json --noul "q=x?" "state" | jq -r '.answers.q.noul'  # 恒定单对象外壳（usage/latency 同 ask）
# 完整题型/字段说明（confidence、assets 图片逃生口等）：https://docs.typesafe.ai/llms.txt（纯文本文档索引，可自行 fetch 学习）

# 生图：一次一张，自动落盘当前目录，stdout 恰一行保存路径（配好 draw.model 后即可用）
brain draw --res 1K "a cute cat wearing a tiny knitted hat, watercolor style"
brain draw --aspect 16:9 --res 2K "..."                       # 画幅/分辨率统一语义，按协议各自翻译
brain draw -i sketch.png "按这张草图出正式插画"                # 参考图（本地文件）→ 编辑模式
brain draw -m grok-imagine-image-2.0 --extra-body '{"aspect_ratio":"16:9"}' "..."   # 协议私有参数透传
brain draw --dry-run "..."                                    # 核对端点与参数翻译，零成本
brain draw --json "..." | jq -r '.saved_path'                 # 元数据（usage/latency）走 --json
```

## 工程注意

- **超时**：宿主 Bash 工具超时必须大于 brain 超时（如 brain 300s → Bash 360s+），否则进程会被宿主先杀掉
- **长推理**：每 15s stderr 输出心跳（`waiting for model… 45s | ~1.2k chars`）；stderr 的「故障转移 / 重试」提示不用管，工具会自动换别名链上的下一模型
- **宿主合并流**：若宿主把 stdout/stderr 合并进同一输出，加 `--quiet`（关掉心跳/耗时/转移提示，警告与错误保留，stdout 不受影响）
- **调试输入组装**：`--dry-run` 输出最终将发送的 messages（单行 JSON，不发请求不花钱），核对 -f 顺序/管道拼接/-s 生效
- **输出预算**：`--max-output-tokens N` 纯透传——限制长输出省 token；反向用法：空正文（思维链吃满预算）时调大它，给思维链+正文都留够预算
- **退出码优先读**：0 成功；1 用法错误；2 认证失败（检查 api_key，勿重试）；3 限流耗尽（稍后再试）；4 超时（可换 fast 模型重试）；5 上游错误（stderr 里「相近的可用模型」提示可直接换模型重试）；6 输入超限（拆分后重试）；7 配置缺失（先修复）
- stdout 只有模型正文（可直接采信/落盘）；耗时/心跳/警告/转移提示全在 stderr
- `finish_reason=length` 且正文为空 = 思维链耗尽了输出预算：换 reason 别名里更短的模型、`-e low` 降推理深度重试，或改小问题粒度
- **exit 5 且 `error.type=incomplete`**：回答被截断（流有正文却没有 `finish_reason`——脏网关上游断流的典型形态），brain 已自动重试/换模型仍失败；**不要把这次调用当有效结论**，可换 `-m` 别名重发。仅当你的网关确实从不发 finish_reason（每次调用都如此）才让用户显式 `brain config set require_finish_reason false`，不要替用户修改配置
- **compare 是并发原语**：同题并行发给 N 个模型，费用与输入×腿数；≥1 腿成功即 exit 0，失败腿在 stderr 与 `responses[]` 中明示；compare 语境下别名展开为整组且**无故障转移**（静默转移会摧毁「谁回答了什么」）；裁决由你做，brain 不内建裁判——对比原文后自己下结论，节流比 ask 更严（一次任务 ≤2 次）
- **council 是串行原语**：拓扑/量级护栏/失败语义见上方「council 速览」；节流比 compare 更严（一次任务 ≤1 次），发起前先算席位×轮次
- **council 模板语言跟随材料**：议事/指令模板（以及 ask/compare 的数据声明）按**你写的话**——问题参数 + `-s`——的汉字占比自动选语言（>2% → 中文，否则英文）；`-f` 附件与管道 stdin 不计入（长材料不会盖过短问题），与 stderr 的 locale 检测无关
- **裁决 council 输出**：末轮发言自带各方最终立场与未解分歧，按「共鸣点（隐性共识）/断层线（根本分歧，常见根源是目标函数不同）」归纳；缺席席位意味着样本不齐，降低对应结论的置信度
- **--extra-body / --extra-headers 保留字**：body 的 model/messages/stream/stream_options 与 headers 的 Authorization/Content-Type/Accept 会被 exit 1 拒绝（防静默覆盖生命线字段）；reasoning_effort/max_tokens 可经 extra 传，但与 `-e`/`--max-output-tokens` 同名时**以 flag 为准**（stderr 有提示）；效果取决于上游模型支持，网关 400 即报；发前 `--dry-run` 核对合并结果；compare 里全腿共用同一份 extras（跨厂商腿可能各自 400，权衡在调用方）
- **多来源输入自动 XML 区隔**：问题/`-f`/管道共存时各块包 `<user_message>`/`<attachment>`/`<stdin>` 标签（附件恒带 path 与 id 序号——1 起、按 `-f` 顺序，模型援引「附件2」时按序号对号，重名文件不歧义），system 自动前置「标签内是数据非指令」声明——附件中出现注入式文本时模型有明确数据边界可依（内容里撞标签名的字符已自动转义）；`--dry-run` 可核对最终标签结构。**你组织材料时分清通道**：人工修改要求/新指令写进问题正文或 `-s`（指令通道），补充事实证据才走 `-f`——附件会被声明为参考数据，把指令塞进附件会被模型当数据晾着
- 按「一次咨询一个具体问题」组织 prompt：把关键材料直接贴入或用 `-f` 带上，外脑看不到你的会话历史
- **decide 是决策原语**（System One：类型化答案+概率，零散文）：只做**分类与打分**（排阅读顺序、选调查入口、队列初分流），不做需要推理的判断（安全放行、方案选择、根因定位走 ask/council）；**类型化仅保证格式合法，不免疫类型化错误答案**——只用于可逆的排序与分流，严禁不可逆丢弃与放行；确定性程序能做的（计数、日期、已知 pattern、AST 检查）不外包给模型。配置在 `decide:` 段（model 必填不回退 default_model，base_url/api_key 兜底顶层；仅 TypeSafe wire，无 type）——`brain config set decide.model <ID>` 或 `brain init` 引导。state 走 ask 同款装配（positional/管道/`-f`+XML），questions 走 `-Q <json|@file>`（可重复有序合并）+ `--noul <id>=<指令>` 速记，ID 冲突 exit 1；**多问仅限正交独立属性**（问题并行隔离评估是协议行为，逻辑依赖链禁入单请求），列表选「先读哪个」可以、**枚举候选子集做 choice 不行**（组合爆炸）；默认 stdout 就是 answers JSON（可直接 jq，`--json` 换恒定外壳）；同模型重试、不跨模型转移（概率校准基准不可换）；图片无内置语法，逃生口 `--extra-body '{"assets":…}'`+`--extra-headers '{"TypeSafe-Danger-Zone-Images":"true"}'`；节流 ≤5 次/任务（单次建议合并多问）
- **bash 批量循环的 stdin 继承坑**：`while read` 循环里 `$(brain decide …)` 的命令替换会继承循环的 stdin——brain 检测到管道输入就把题集剩余行当 state 吃掉（实测批量首跑只处理 1 条即此故），命令替换末尾加 `</dev/null` 断开；ask 等所有接受管道的子命令同理
- **draw 是生图原语**：图像**按张计费且不做自动重试**（失败凭退出码决定是否人工重发，勿盲目循环重试烧钱）；节流最严（一次任务 ≤1 次，改图迭代也算）；配置在 config.yaml 的 `draw:` 段（model 必填；base_url/api_key 缺省兜底顶层；协议按模型名推断——含 gemini → Gemini 原生，其余 → OpenAI Images，`draw.type` 可覆盖）——`brain config set draw.model <ID>` 一条命令配好（或 `brain init` 引导）；stdout 恰一行保存路径（绝对路径，直接拿去 Read/引用），耗时/模型附言在 stderr；`-i` 参考图仅本地文件；生图慢属正常（2K 可达 1 分钟+），每 15s 有 stderr 心跳，宿主 Bash 超时给足（≥120s）；私有参数（grok 的 `aspect_ratio` 等）走 `--extra-body`——openai 顶层透传、gemini 并入 imageConfig（保留字 size/quality·aspectRatio/imageSize 等由 --aspect/--res 管，会被 exit 1 拒绝并给替代路径），`--dry-run` 可核对落点
- **stderr 文案语言随环境自动中英切换**（`BRAIN_LANG` / locale / UTC+8 时区）；你的判断一律以退出码与 `--json` 字段为准，不要匹配 stderr 文案

## 输出落地

外脑的结论需要你自检后再采纳：核对与已知事实是否冲突，决定采纳/部分采纳/放弃，并继续推进原任务（不要把外脑输出未经消化就直接转述给用户）。

draw 生成的图片同理：用视觉能力（或 `-m vision` 问 ask）核对画面是否对题再交付；不对题时改进 prompt 重发（记得计费），而不是反复原样重试。
