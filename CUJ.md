# CUJ — 关键用户旅程验收表

CUJ（Critical User Journey）= 一条真实用户从头走到底的完整路径，中间任何一环断裂，整条旅程即失败。本表逐条列出 brain 的关键旅程，**只服务于发版流程**：

- **谁看**：发版的人（维护者本人，或代办发版的 agent）。不随 Release 包分发（[打包脚本](blood/tools/package-release.sh)只复制分发所需文件），也不进技能目录——终端用户看 README，宿主 Agent 看 SKILL.md，本表只给造这两样东西的人看。
- **何时跑**：每次发版前把可跑条目走一遍（建议最小集见下）；新增**行为类**变更时，先补/改对应行再发版；纯文档/文案可不补。
- **与 DESIGN.md 第 7 节的分工**：第 7 节按里程碑回答「功能做完了没有」；本表按旅程回答「用户路径现在还走得通吗」。里程碑完成 ≠ 旅程走得通——多条旅程的裂缝正是历次真实事故的来源（见文末事故登记）。

## 约定

历史验收记录中的 `.go` 测试文件保存在 [archive/golang](https://github.com/icheer/brain-cli/tree/archive/golang)。当前构建和回归入口见 [Blood 开发文档](blood/README.md)。

- 变体：**dry** = 零成本可重复（`--dry-run` / 构造错误 / 模拟环境 / 单测）；**live** = 真实网关、真实计费，发版时挑关键条目跑。
- 状态：✅ 通过 / ⚠️ 部分通过 / ⬜ 未验证。最近验证填版本号（记不准填「开发期」）。
- **发版建议最小集**：J1、J3、J4、J5 + 当次改动直接相关的行。

## 安装与升级

| # | 旅程 | 变体 | 验证方式 | 状态 | 最近验证 |
| --- | --- | --- | --- | --- | --- |
| J1 | 全新 Linux/macOS：install.sh → `--version` → ping 报配置缺失并给修复指引 → init → ask 首问成功 | live | 发版冒烟（本地 .env 联调） | ✅ | v0.13.0 |
| J2 | 全新 Windows Git Bash：同 J1，装 brain.exe、全局 ~/bin、PATH 提示 | dry + live 实机 | 模拟 MINGW 环境（fake uname/curl）+ 用户实机 | ⚠️ 实机止于 v0.10.1，此后仅模拟 | v0.10.5 (dry) |
| J3 | 存量升级裸跑：四种安装形态（全局软链 / 全局二进制 / 双副本 / 仅技能目录）自动检测、按同模式升级 | live | 发版后本地安装器冒烟（软链形态）；其余形态开发期实测 | ⚠️ 仅软链形态随发版回归 | v0.13.9 |
| J4 | 升级三方同版本：binary / SKILL.md / install.sh 与 Release 一致 | live | 发版后核对三者版本一致 | ✅ | v0.13.9 |
| J5 | `sh install.sh`（dash 环境）：一行明确指引退出，不抛 Illegal option（中英双语） | dry | dash 显式调用 + CI 门禁 | ✅ | v0.13.9 |
| J6 | 旧版环境 wget 最新 install.sh 手动复制一次，此后进入自动升级轨道 | live | 用户 0.10.2 VPS 实操 | ✅ | v0.10.5 |
| J19 | 卸载：四形态逐一反向拆除 + 空环境幂等 + 悬空软链 + 互斥参数拒绝 + 中英双语 | dry | 沙盒矩阵（BRAIN_INSTALL_DIR/BRAIN_GLOBAL_BIN 重定向） | ✅ | v0.13.2 |
| J38 | Linux 缺 libcurl 或已有失效缓存时修复，校验失败中止，业务错误不重放 | dry | 对候选包执行 `blood/tests/bootstrap.py` | ✅ | v0.14.1 |
| J39 | 安装器写入新文件后失败也要回滚原程序 | dry | 隔离执行 `blood/tests/update.py` | ✅ | v0.14.1 |

## 配置与首次使用

| # | 旅程 | 变体 | 验证方式 | 状态 | 最近验证 |
| --- | --- | --- | --- | --- | --- |
| J7 | brain init 向导：base_url / api_key / 默认模型 / 别名生成 / draw 段可选步骤（留空兜底、EOF 安全）；覆盖重建保留既有别名与 draw 段 | live | 新环境走一遍向导 | ✅ | v0.11.2 |
| J8 | BRAIN_CONFIG / BRAIN_BASE_URL 切换端点（混用多网关场景，models.json 缓存按 base_url 隔离不串台） | dry + live | 单测双网关切换矩阵 + 第二份配置发起调用 | ✅ | v0.13.1 |
| J9 | 退出码语义抽查：2 认证失败 / 3 限流 / 4 超时 / 7 配置缺失 | dry | 改错 key、断网、空配置构造 | ✅ | 开发期 |

## 日常调用（ask）

| # | 旅程 | 变体 | 验证方式 | 状态 | 最近验证 |
| --- | --- | --- | --- | --- | --- |
| J10 | 多来源输入：管道 + `-f` + `-i` 共存 → XML 区隔正确（附件 id 序号按 `-f` 顺序、保留字标签在附件/stdin/发言内容中已转义、问题里标签字面量与单管道裸发均不误触发声明、非 UTF-8 管道 exit 1 拒绝），`--dry-run` 可核对标签结构 | dry | `--dry-run` 输出 messages 检查 + 单测矩阵 | ✅ | v0.13.1 |
| J11 | `--json` 恒定单对象：成功 / 失败两形态 jq 均可直接解析，error.code = 退出码 | dry + live | 成功与构造失败各一次 | ✅ | 开发期 |
| J12 | 长推理不中断：>60s 请求心跳正常、SSE 保活、重试吃同一总预算 | live | 真网关长推理（one-api 系脏网关） | ✅ | 开发期 |

## compare / council / draw

| # | 旅程 | 变体 | 验证方式 | 状态 | 最近验证 |
| --- | --- | --- | --- | --- | --- |
| J13 | compare 并发：多腿 + `--blind` 匿名 + `--json` responses[] | live | 真网关 2 腿实弹 | ✅ | v0.10.x |
| J14 | council 干跑：`--order` 三策略调度矩阵、`--blind` 全链路匿名、透镜表展开与误写别名告警、缺席/SIGINT 语义 | dry | 单测矩阵 + `--dry-run` | ✅ | v0.13.2 |
| J15 | council 实弹小规模：2 席 2 轮，stdout 分隔头时间序、末轮自动收尾 | live | 真网关 | ✅ | v0.10.4 |
| J20 | draw：无 draw 段 exit 7 指引 → dry-run 零网络 → live 1K/2K 文生图 + `-i` 参考图编辑 → `--json` 恒定单对象 → 退出码映射（401→2）；**双协议各自 live 至少一发**；`draw.type` 覆盖与 base_url 智能拼接抽查；`--extra-body` 透传（openai 顶层 / gemini imageConfig）与保留字拒绝抽查 | dry + live | httptest 矩阵 + 真实网关（gemini 原生 + openai images 双路径；extras dry 双协议、`-i` edits live 即 banner 补址一发） | ✅ | v0.11.4 |
| J21 | decide：无 decide 段 exit 7 指引 → `-Q`/`--noul` 合并与 ID 冲突 exit 1 → dry-run 零网络 → live 单 state 多问（noul+choice+score 混合）→ 默认 stdout=answers JSON 可 jq、`--json` 外壳恒定单对象 → 退出码映射（401→2/超时→4）→ `--extra-body` 保留字拒绝 → 逃生口图片路径 dry-run 形状抽查 | dry + live | httptest 矩阵 + 真实 TypeSafe wire 端点（OpenRouter `google/gemini-decision-1`：live 混合三型一发 652ms + `--json` 外壳一发 413ms，usage/cost 透传 $9.6e-06） | ✅ | v0.12.0 |
| J23 | 流终止判定（issue #1）：fixture 矩阵——干净 EOF 无 finish / `[DONE]` 无 finish / new-api 断流形态（合成 usage+`[DONE]`）均 exit 5（`error.type=incomplete`、正文丢弃、同模型重试→换模型；纯文本与 `--stream` 语义）→ finish 后无 `[DONE]`、finish+usage 正常 exit 0 → `config set require_finish_reason false` 后放行（exit 0 + stderr 警告，get/set 布尔校验，非法值 exit 1） | dry | httptest fixture（形态取自 one-api/new-api 源码阅读，未经真实中转实例复现） | ✅ | v0.13.3 |
| J24 | 内置提示词语言（2026-11-30）：英文长附件 + 中文问题 → 中文模板、中文长附件 + 英文问题 → 英文模板、纯附件退回全文、ask/compare 数据声明同判定且中英各一版、无标签块不注入；council 议事规则明示标签非输出格式 | dry | 单测（`--dry-run` 请求形状） | ✅ | v0.13.3 |
| J25 | 技能英文版与 decide 说明（2026-11-30）：`skills/brain/SKILL.md` 正文改英文（frontmatter description 保留双语；规则/flag/退出码/示例逐条对照中文原文无损）——两席 council（reason，3 轮 fixed）各出终稿后裁决；README 中英补「ask vs decide」「为何不直调 API」「工单批处理循环」示例，实跑 3 条工单分类通过；v0.13.5 去掉技能正文里的版本历史 | dry + live | 单测漂移守护（`skill_test.go` 标记列表跟随英文标题）+ README 工单批处理示例真网关实跑 3 条 | ✅ | v0.13.5 |
| J26 | SSE 帧容错（issue #1 第二轮）：多行 `data:` 事件（终止块跨两行 / 美化缩进整块 / 带 usage 的终止块 / 流内 error 块）与流首 UTF-8 BOM（多块、单块应答）均正常解析——exit 0、正文完整，流内 error 归类 upstream；对照 LF 单行、无空行分隔、`data:{` 无空格、空 data 行、非 JSON data 行、注释行行为不变；未闭合片段仍判 incomplete / 无内容；纯 CR 行终止不支持（exit 5「没有任何内容」，响亮失败） | dry + live | httptest（`sse_framing_test.go`，17 种形态）+ 假网关二进制级对照（23 种帧形态走 ask，多行 / BOM / 流内 error 的代表形态另走 compare、council、`ping -m`；修复前后逐项比对）+ 真网关 ask（JSON / `--stream`）/ compare / council 冒烟 | ✅ | v0.13.6 |
| J27 | 退避预算不足（issue #1 第二轮）：可重试错误 + 剩余预算不够下一次退避（含 429 的 `Retry-After` 大于剩余预算）→ 恰好一次请求即收场，exit 4、`error.type=timeout`、消息保留触发重试的原始错误；ask / compare（单腿失败 exit 0、全失败 exit 4）/ council（缺席 exit 0、全失败 exit 4）均不得 panic，`--json` 恒为完整单对象 | dry | httptest（timeout 1s + retry_max 2）+ 假网关二进制级对照（修复前 compare / council 进程 panic：exit 2、stdout `"error":null`）；撤掉修复后本行回归测试必须失败 | ✅ | v0.13.6 |
| J28 | 输出交付（issue #5）：stdout 写失败（立即 ENOSPC / 先收 3 字节再 ENOSPC / 短写不报错）× ask 纯文本、`--json`、`--dry-run`、`--stream`、compare、decide、models → 一律 exit 1、stderr 说明写入 stdout 失败；同样命令在正常 writer 下全部 exit 0；命令自身失败（401）保留 exit 2 | dry + live | 注入失败 writer 的矩阵（`contract_batch2_test.go`）+ 真二进制 `> /dev/full` 实跑（修复前 exit 0） | ✅ | v0.13.7 |
| J29 | 输入上限极值（issue #8）：`--max-input-bytes` 取 int64 最大值时管道 stdin 与 `-f` 附件完整保留（ask `--dry-run` 与真实请求、app 层 Assemble）——此前 limit+1 溢出成负数、静默读成空、exit 0 | dry | 单测矩阵（上限 / 上限+1 字节读出 / int64 最大值）+ cmd 层假网关 | ✅ | v0.13.7 |
| J30 | 多行 data 事件的拼接顺序（issue #1 第三轮）：事件内嵌套对象那一行单独是合法 JSON（位于事件中部 / 尾部）→ 与单行等价形态结果一致（exit 0、正文与 finish_reason 完整）；「非 JSON 行后无空行接合法块」的既有容忍不变 | dry | httptest 固定报文（`sse_framing_test.go`）；修复前判 incomplete | ✅ | v0.13.7 |
| J31 | 有界响应读取（issue #4 / #6 及其追加）：models / decide / update 版本查询恰好 1 MiB 合法、1 MiB + 1 字节显式失败；图像下载 128 MiB + 1 字节显式失败；update 读到 Content-Length 不符的截断体 → 不当成查到版本（exit 5、重试后报读取失败） | dry | httptest 恰好上限 / 超一字节对照 + 劫持连接的截断体；修复前四种超限均报成功 | ✅ | v0.13.7 |
| J32 | council 发言顺序缺省（issue #14，2026-12-02）：2 席位默认 fixed（A-B-A-B，`order` 字段=fixed）、≥3 席位默认 rotate（起始席位逐轮前移、无人连续发言）、显式 `--order snake/rotate/fixed` 原样生效、非法值 exit 1；实弹 2 席位 3 轮（每轮同序）与 3 席位 2 轮（第 3 席为不存在的字面 ID、全程缺席，第 2 轮起始席位前移）的 stdout 分隔头时间序 | live | 单测调度矩阵（`--dry-run` 2/3 席位 × 四种取值）+ 真网关 | ✅ | v0.13.8 |
| J33 | `--json` 单对象承诺覆盖参数校验（issue #15）：ask / compare / council × `--max-output-tokens=-1` / `--extra-body=not-json`，council × `--rounds=0` / `--order=invalid`，以及 `--dry-run`、`--stream` 与 `--json` 互斥 → 一律 exit 1、stdout 恰一行 JSON（`error.code=1`、`type=usage`、message 非空）、stderr 保留诊断、零网关请求——此前 stdout 为空 | dry | 单测矩阵（TestJSONErrorEnvelopeEarlyValidation，修复前失败）+ 真机二进制逐条核对 | ✅ | v0.13.8 |
| J34 | 数值参数钳制（用户要求，2026-12-02）：ask / compare / council / decide / draw / ping 的 `--timeout`、`--max-input-bytes`、`--max-output-tokens`、`--rounds` 取下界外 / 上界外 → exit 1、stderr 点名 flag 并写明范围、`--json` 输出 `error.code=1` 单对象、零网关请求（此前负数的 `--timeout` / `--max-input-bytes` 被静默忽略）；边界值（0、上限值、`-r 20`）放行且请求形状不变 | dry | 单测矩阵（TestNumericFlagClamps，17 个越界用例 + 边界放行）+ 真机二进制逐条核对 | ✅ | v0.13.8 |
| J35 | 盲评诊断脱敏（issue #13）：compare 单腿 / council 单席 404 且响应体点名模型 → `--blind --json` 输出不含真实模型名，`error.message` 以 Model_X 指代出事席位，`code` / `type` / `upstream_status` / `retryable` 不变，stderr 保留真实诊断；非盲评 JSON 原样；短名是长名前缀时长名先替换 | dry | 单测（TestBlindJSONErrorScrub，去掉脱敏即失败）+ 真机二进制核对 | ✅ | v0.13.8 |
| J36 | 建议项排序（issue #12）：缓存里前缀命中排在 5 条以上近似项之后时，stderr 提示的第一条仍是前缀命中、总数仍为 5、近似项内部保持遍历序 | dry | 单测（TestSuggestPrefixSurvivesCap） | ✅ | v0.13.8 |
| J37 | council `--json` 的 `order` 字段（issue #14 追加）：与 `--dry-run` 一致，回报落定后的策略——2 席位缺省 fixed、3 席位缺省 rotate、显式 snake/rotate 原样；此前成功响应缺此字段（文档与 issue 回复均声称有） | dry | 单测（TestCouncilJSONOrderField，补字段前失败）+ v0.13.9 发布二进制对本地假网关核对（2 席位 fixed / 3 席位 rotate / 显式 snake，与 `--dry-run` 一致） | ✅ | v0.13.9 |
| J22 | update：无技能目录 exit 1 指引（--global 裸装或自定义路径自管）→ 发现链三层（实路径向上/候选表 ~/.claude\|.codex\|.agents/--skill-dir 显式）→ `--check` 零下载报 current/latest（本地高于远端不反向降级、GITHUB_TOKEN 提额与 403→302 重定向兜底）→ live 就地升级 old→new（.old 零残留、失败与 SIGINT 中断均回滚、无关路径二进制不误删、install.sh 识别 .old 形态且 SHA256 Fail-Closed）→ install.sh 退出码原样转发 | dry + live | httptest + 沙盒 install.sh 矩阵 + 真实全流程 | ✅ | v0.13.2 |

## 宿主集成（最重要的欠账区）

| # | 旅程 | 变体 | 验证方式 | 状态 | 最近验证 |
| --- | --- | --- | --- | --- | --- |
| J16 | 宿主 Agent 仅凭 SKILL.md 自主决定**是否**调用 brain（该调调、不该调不调、一次任务节流 ≤3 次） | live | 真实任务 trace 复盘触发率 | ⬜ | — |
| J17 | 宿主检索 SKILL.md 能找到 council 章节并正确计算席位×轮次预算；frontmatter 合法且代码块子命令与 CLI 注册表零漂移 | dry | [技能文档检查](blood/tests/commands.py)（`test_skill`）+ grep 探针；v0.13.9 新增四条宿主规则后复核（章节标题、关键标记、四条规则在发布包与安装后的 SKILL.md 中均在） | ✅ | v0.13.9 |
| J18 | 超时协作：宿主 Bash 超时 > brain --timeout，长 council 不被宿主先杀 | live | 真宿主跑长 council | ⚠️ 开发期实弹过，未做专项 | — |

## 事故登记（本表存在的理由）

- **v0.10.2 存量环境**：SKILL.md 未随升级同步 → 宿主 grep 不到 council 章节，凭 `--help` 摸黑发起 3 席×4 轮 → J4 / J6 / J17
- **v0.10.3 发版**：包内成员名带 `skills/brain/` 前缀，手工造包未暴露、真实包验证才发现 → J3 / J4
- **v0.10.1 前**：Windows Git Bash 全程装不上（brain.exe 成员名不匹配 + /usr/local/bin 落在 Git 安装目录不可写）→ J2
- **v0.10.5 前**：sh=dash 环境报 `set: Illegal option -o pipefail` → J5
- **v0.11.0 发版**：draw openai 路径把 `n` 发成字符串 `"1"`，new-api 系网关按 uint 解析直接 400——golden 测试把错误形状锁进了断言（假网关不校验类型故全绿），且发版时 openai 路径无 live 实弹（当时无可用端点）只有 httptest；用户附真实可用 payload 对照即现形，v0.11.1 修复 → **J20（双协议 live 各至少一发 + golden 须对照已知良好 payload 校类型）**
- **v0.13.5 及之前（外部用户 QA 发现，issue #1 第二轮）**：退避放不进剩余预算时超时原因为 nil（v0.1.0 起即存在）——`ask` 的 `error.message` 是 fmt PANIC 乱码，`compare` / `council` 落账时直接调用 `Error()`，整个进程 panic（exit 2、`--json` 输出 `"error":null`）。漏网原因：引擎单测覆盖了这一行，却只断言错误类型、从不读消息；cmd 层测试一律 `retry_max: 0`，失败路径从未走到退避分支。v0.13.6 修复 → **J27（失败路径的消息也要被断言；带重试的失败旅程至少跑一次 `retry_max ≥ 1`）**

- **v0.13.6 及之前（外部用户 QA 批量发现，issue #2–#8）**：四类「静默当成功」——① stdout 写失败仍 exit 0（各命令普遍丢弃 `fmt.Fprint` 返回值，磁盘满时调用方没拿到结果）；② `--max-input-bytes` 取 int64 最大值时 `limit+1` 溢出，stdin 与附件被静默读成空；③ `io.ReadAll(io.LimitReader(body, limit))` 读满上限即止且不报错，超限响应的前缀被当成完整数据（models / decide / 图像下载），update 另丢弃了读取错误；④ v0.13.6 的多行 `data:` 修复先试单行再拼接，嵌套对象行被提前分派。漏网原因：前两类是「失败路径的返回值没人读」——与上一条 nil 超时原因同源（只测了成功路径，或只断言类型不读内容）；后两类是上限用例只测了「明显超限」，没有「恰好上限 / 超一字节」的边界对照。v0.13.7 修复 → **J28–J31（写/读的返回值必须被断言；凡有上限的读取都要有恰好上限与超一字节两档对照）**

> 规则：每次真实事故，除了修复，还要回填一行「哪条旅程本可拦住它」——旅程表没拦住的事故，说明缺一行或该行没跑。

## 开发插曲（未上线、未影响用户）

- **v0.10.6**：开发期在仓库内裸跑 install.sh（真包安装路径），自更新机制把未提交的新版脚本覆写回已发布版——脚本身处技能目录即合法自更新目标。对策：仓库内冒烟必须先提交或用沙盒副本（已记入 DESIGN 与发版清单 memory）→ J3/J4
- **v0.11.0**：沙盒全新安装冒烟只重定向了 `BRAIN_INSTALL_DIR` 没重定向 `BRAIN_GLOBAL_BIN`——裸跑的形态检测发现既有全局软链后按设计「重指向当前目录」，把 `/usr/local/bin/brain` 重链到了沙盒临时目录。对策：沙盒安装冒烟必须**同时**重定向两个环境变量；误指后重跑规范位 install.sh 即原位恢复 → J1/J3
