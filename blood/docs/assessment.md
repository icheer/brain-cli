# Blood 首轮迁移验证记录

> 本文记录提交 `7e7d330` 时的初始结果。后续已接入[十个命令](../README.md)和六平台交叉构建，最新实测见[体积与依赖](size.md)。

2027-01-01，在 Debian 12 x86-64 上对照 Brain v0.13.9 后的提交 `347d59a` 和 [anomalyco/blood v0.0.30](https://github.com/anomalyco/blood/releases/tag/v0.0.30)。以下是实验分支的决策依据。当时的代码和发布规范见 [Go 存档分支](https://github.com/icheer/brain-cli/tree/archive/golang)。

## 结论

可以用 Blood 实现网关 CLI。现阶段保留 Go 版发布和安装路径，按可独立验收的命令迁移。Brain 的主要耗时来自等待模型和网关，重写没有已证实的端到端速度收益。更有价值的实验是用显式服务依赖隔离时钟、网络和输出，用结构化并发管理取消，再比较维护和测试成本。

Go 版有 7,711 行非测试 Go 代码、7,115 行测试代码（含注释和空行）。先把现有 Go 可执行文件当作对照，再检验每个命令对调用方做出的承诺。单凭编译成功或成功路径的正文相同，不能证明可以替换。

## 实测记录

- Go 1.27.3 的 `go test -count=1 ./...` 通过。按当前 CI 设置从 Linux 使用 `CGO_ENABLED=0` 交叉编译，Linux、macOS、Windows 的 amd64 和 arm64 均生成了对应格式的可执行文件。仅在 Linux amd64 运行。
- Blood 0.0.30 配合 Clang 19 成功构建 Linux amd64 程序。在同一台 Linux 上用最小程序尝试其余五个目标，Windows 缺 SDK 导入库，macOS 缺对应链接环境，Linux arm64 缺目标启动文件。只能证明现有环境还不足以复用 Go 的交叉构建方式。后续可使用各平台原生 runner 或补齐相应 SDK。[官方列出的编译器宿主](https://github.com/anomalyco/blood/blob/v0.0.30/README.md#get-started)和可生成的目标是两个概念。
- 从 [Go 帧容错用例](https://github.com/icheer/brain-cli/blob/347d59afda3709d26c444fec9443f0a910b29a65/internal/gateway/sse_framing_test.go) 的 TestStreamFramingTolerance 提取了 [17 组报文](../tests/framing.jsonl)，每行依次为名称、原始响应体、是否应出现 usage。独立探针用 `http.Client.Reactor` 向本地假网关发 POST，每次最多读 13 字节。直接用 [SseParser.step](https://github.com/anomalyco/blood/blob/v0.0.30/pkg/http/sse.blood) 再按 JSON 事件处理，14 组满足 Brain 的正文和终止条件。其余三组分别是事件之间没有空行、非 JSON 行紧挨合法事件、末事件无空行直接 EOF。标准 SSE 与兼容网关的约定存在差异，需保留 Brain 特有的逐行容错。独立缓冲原型加入容错后符合 17 组预期。实际 CLI 的增量交付另由黑盒测试验收。
- 独立 HTTPS 探针在 manifest 中引入 `tls.awslc` 并明确 `allow_ffi: true`，提供 `tls.awslc.Sys` 与 `tls.awslc.Live`。用临时 CA 签发 localhost 证书，系统根证书环境下请求失败，服务端收到零条 HTTP 请求。在 `std.sys.Host` 内层提供 `std.sys.TlsRoots.Test`，用 `set_pem` 仅注入测试 CA 后，17 组容错样本全部通过。未修改系统信任库。使用系统信任根的探针在本机默认构建下为 4,189,160 字节，ELF 仍依赖 libc。它不包含完整 CLI，不能据此推算全量体积或性能。
- 测试未读取项目的真实凭据，未请求真实模型。TLS 探针是一次性验证。黑盒脚本覆盖的范围见 [实验说明](../README.md)。

## 分支验收结果

本机执行 `BRAIN_TEST_TLS=1 ./blood/verify.sh`。5 组 Blood 单测通过。9 组 CLI 黑盒测试通过，覆盖上述 17 种 SSE 正例、首段交付、嵌套对象、断流、超时、错误分类、输出写失败、参数校验和请求格式。两版二进制均通过系统根拒绝未知 CA、可信 CA 接受匹配域名、可信 CA 拒绝错误域名三项测试。Blood 版收到指向明文端点的 HTTPS 307 时返回上游错误，明文端收到零次连接。

当前 Blood 实验版是仅包含单请求 ask 的 Linux amd64 程序，默认构建为 4,352,584 字节。Go 的完整程序经剥离后为 10,088,608 字节。功能覆盖、编译选项和链接方式均不同，这些数字仅作复现记录。Go 主线的 `go vet ./...`、`go test -race -count=1 ./...` 也已通过。

## 后续迁移顺序

1. **单请求（本次已覆盖核心路径）**。验证 ask 的 CLI、请求体、SSE 终止和错误外壳。增量测试让网关等待首段交付后才发下一段。无非空 finish_reason 的流即使收到了 usage 和 [DONE] 也应判失败。
2. **网络和配置**。扩展 HTTPS 和超时验证，补测代理、取消和私有网关策略。再对照 YAML 环境覆盖、别名、配置文件权限、stdin 与附件、重试预算和 fallback。已交付正文后不得重新计费。禁止把测试用信任根或鉴权信息编入发布物。
3. **并发**。compare 允许部分成功，不能让一席失败就取消其他席位。council 首轮并行、后续串行，每次发言独立预算，SIGINT 应交付已有内容并返回 130。优先对照 CUJ J13–J15、J27、J32、J35、J37。
4. **其他协议与运维**。decide 保持 questions 键序，draw 验证 multipart、双协议、响应上限和原子落盘，禁止自动重试。再补齐配置、缓存、ping 与自升级路径，尤其要复测 Windows 安装和升级失败回滚。
5. **发布决策**。先用相同黑盒用例对照六个平台，复核依赖、包名、校验和、安装器与技能版本同步。公开发布前单独评估上游的生产使用警告。

## 固定版本的参考资料

- [发布说明](https://github.com/anomalyco/blood/releases/tag/v0.0.30)明确标注 early pre-alpha，1.0 前不保证兼容，并对加密、TLS 及绑定给出生产警告。版本和锁文件一起更新。
- [HTTP 客户端](https://github.com/anomalyco/blood/blob/v0.0.30/pkg/http/README.md)说明了 Reactor 的流式读取和分阶段超时。ClientFetch 会缓冲响应。默认私网和明文限制需要按目标显式配置。
- [AWS-LC 后端](https://github.com/anomalyco/blood/blob/v0.0.30/pkg/tls/awslc/README.md)只支持 TLS 1.3，预编译列表包含 macOS x64，未列 Windows arm64。底层库和 Blood 新绑定的审计状态不同。
- [包和权限](https://github.com/anomalyco/blood/blob/v0.0.30/docs/guide/packages.md)说明依赖授权、版本锁与缓存。可用 `./bloodw guide http`、`./bloodw guide concurrency` 和 `./bloodw show --sig http.Client` 查询本地版本，避免照搬其他版本的 API。
