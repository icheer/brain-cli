# Brain 的 Blood 实现

`blood/` 目录维护 Brain 的 Blood 主实现与六平台 slim 发布链路（自 `v0.14.0` 起作为默认 Release 产物；历史实现保存在 [archive/golang](https://github.com/icheer/brain-cli/tree/archive/golang)）。迁移依据、工具链实测、风险与后续顺序见 [评估记录](docs/assessment.md)。

## 命令覆盖

十个业务命令已接入同一个 [Blood 入口](src/dispatch.blood)。两种构建共用命令、配置、缓存和输出代码，运行时不需要 Go 或 Python。六平台均发布约 1 MB 的 slim，Linux 另有[静态兼容版](docs/compat.md)。

| 命令 | 已接入的功能 |
| --- | --- |
| `ask` | 位置参数、管道、文件和图片，系统提示词、推理参数、请求扩展、流式输出、心跳、重试与故障转移 |
| `compare`、`council` | 首轮并发、盲评、多轮发言顺序、中断和部分失败结果 |
| `decide` | System One 问题集、`--noul`、请求预览、保留答案顺序 |
| `draw` | OpenAI 和 Gemini 协议、参考图、下载与本地保存，失败不自动重放绘图请求 |
| `init`、`config` | 交互初始化，路径、查询、列表、编辑与写入，显示时隐藏密钥 |
| `models`、`ping` | 列出别名和模型、刷新或复用本地缓存、探测网关 |
| `update` | 查版本、限流回退、调用技能目录中的安装脚本、转发退出码与失败回滚 |

## 使用边界

- **仅用临时配置和测试凭据**。默认会读取系统用户配置目录下的 `brain/config.yaml`，`BRAIN_CONFIG` 可改用测试文件。命令行优先于环境变量，环境变量优先于文件。初始化时输入密钥会回显，写回 YAML 会重新排版且不保留注释。
- 默认构建使用 Blood HTTP 与 AWS-LC。精简构建通过 C 接口复用系统 libcurl 或 WinHTTP。允许回环明文 `http://127.0.0.1:端口` 与 `http://localhost:端口`，不自动跟随重定向。精简版支持 HTTPS 代理，回环地址始终直连。详见[体积与依赖](docs/size.md)。
- 版本号统一维护于 [src/version.blood](src/version.blood)（当前 `0.14.1`）。执行 `update` 会调用技能目录中的 `bash install.sh`。Windows 锁定的旧文件可能要等下次升级才能清理。
- 使用实验工具链 Blood 0.0.30，上游尚未保证向后兼容，TLS 和加密绑定未经审计。中英帮助已对照验证，部分错误提示仍为英文。[六平台原生测试](https://github.com/icheer/brain-cli/actions/workflows/native-smoke.yml)覆盖基本请求和流式输出，未穷尽各系统的证书信任与中断时机。WinHTTP 同步调用可能等到下一次读取或超时才响应取消。

## 构建和验收

使用 [Anomaly Blood 0.0.30](https://github.com/anomalyco/blood/releases/tag/v0.0.30)。Linux x86-64 需要 Clang 16+，本机验证使用 Clang 19。验收另需 Python 3.10+。构建、测试和打包均无需 Go 工具链。首次解析依赖需要访问 GitHub。

在仓库根目录执行以下命令。

```sh
(cd blood && ./bloodw pkg fetch)
./blood/verify.sh
# 同时验证 Linux amd64 精简版，需 libcurl 开发头文件和运行库
BRAIN_TEST_SLIM=1 ./blood/verify.sh
# 加测临时证书及隔离升级，需 OpenSSL 和 bubblewrap
BRAIN_TEST_SLIM=1 BRAIN_TEST_TLS=1 ./blood/verify.sh
# 已准备交叉编译 SDK 时可运行，体积超标会在构建结束后返回非零状态
./blood/tools/cross.sh
```

验收脚本检查 Blood 源码、运行单测、构建 Blood CLI，然后用本机假网关逐个检查所选构建的请求、输出和退出码。产物放在 `blood/bin/`，不会覆盖已安装的 brain。只构建 Blood 版可在本目录执行以下命令。

```sh
mkdir -p bin
./bloodw build --frozen -o bin/brain
```

`bloodw` 优先使用 `${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/0.0.30/` 下解压的官方工具链，否则使用 PATH 中的 blood。缓存内若存在 Debian 12 amd64 的 `llvm/usr/bin/clang-19`，默认仅在编译器进程内启用它。可显式设置 BLOOD_CC 选择其他版本。工具链、系统库和可执行文件均不进入仓库。

## 本机试用

只用测试占位值。下面的干跑只展示消息，不发送请求。

```sh
tmp=$(mktemp -d)
touch "$tmp/config.yaml"
chmod 600 "$tmp/config.yaml"
BRAIN_CONFIG="$tmp/config.yaml" BRAIN_BASE_URL=http://127.0.0.1:8080 BRAIN_API_KEY=test-only \
  ./bin/brain ask -m vendor/test --dry-run '你好'
rm -f "$tmp/config.yaml"
rmdir "$tmp"
```

## 黑盒验收

[跨命令测试](tests/commands.py) 覆盖双语帮助、零请求预览、并发屏障、部分失败、中断退出码、两套绘图协议、决策结果、配置、缓存回退与技能文档。中英文帮助直接维护在 [help.blood](src/help.blood)。

[命令样本](tests/commands.json)固定了迁移前的请求与输出。测试会替换临时网关地址，忽略耗时和随机保存路径，另行校验文件内容。修改协议时，请逐项审阅样本差异。

[升级测试](tests/update.py) 在独立网络命名空间内模拟 GitHub 和安装脚本。它检查限流回退时不会跨主机传递令牌、仅检查时不调用安装器、失败返回 37 并恢复文件，以及成功替换。需要允许创建网络命名空间并在其中监听 443 端口。

[测试程序](tests/contract.py) 用临时 HOME 和空白凭据环境启动 CLI，注入假密钥和本机随机端口，通过临时配置关闭重试。请求按路径、头和解析后的 JSON 比较。响应按退出码、正文换行和 JSON 比较，耗时只校验类型和范围，错误消息只检查非空。程序不能输出测试密钥。

- 17 种 SSE 正例，包括 BOM、CRLF、无空行、多行嵌套对象和末事件直接 EOF。假网关按 7 字节发送 HTTP 分块。
- 首段输出交付后才允许网关发送结束块。缺少 finish_reason 时，默认输出丢弃半截正文，流式输出保留已经交付的部分。
- 测试鉴权失败、限流、上游错误、流内错误、超时，以及参数错误和干跑零请求。在 Linux 下另用 /dev/full 检查 stdout 写失败时的退出码。
- 单独复跑某项可在本目录执行 `python3 tests/contract.py bin/brain Contract.test_incremental`。当前脚本依赖可监听管道的 POSIX 环境。

[故障转移测试](tests/fallback.py) 另行开启重试并记录每次请求的真实模型、路径和鉴权头。逐项对照配置覆盖、错误 YAML、404 切换、500 退避、429 超预算、鉴权中止和流式输出后禁止重放。

## TLS 1.3 验收

在支持 bubblewrap 的 Debian Linux 上，安装 OpenSSL 和 bubblewrap 后，可在仓库根目录执行 `BRAIN_TEST_TLS=1 ./blood/verify.sh`。脚本在临时目录创建 CA、服务端证书及私钥，逐个测试所选构建的可执行文件。只在测试子进程中将临时 CA 只读挂载到 Debian 的证书路径。系统证书库不变，测试结束后临时文件自动清理。

[验收脚本](tests/tls.py) 要求使用系统根连接未知 CA 失败，信任测试 CA 且域名匹配时收到一次 POST，信任测试 CA 但域名错误时仍失败。两种失败场景均不得收到 HTTP 请求。另发送指向明文地址的 307 重定向，要求返回上游错误且明文监听端收到零次连接。
