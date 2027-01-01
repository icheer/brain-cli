# Brain 的 Blood 实验版

这个目录独立构建。正式版继续由仓库根目录的 Go 项目发布。迁移依据、工具链实测、风险与后续顺序见 [评估记录](docs/assessment.md)。

## 当前边界

- 支持文本 `ask`、`-m/--model`、`--timeout` 和互斥的 `--json`、`--stream`、`--dry-run`。两种构建共用 YAML 配置、别名、重试和故障转移逻辑。优先读取 `BRAIN_CONFIG` 指定的配置文件，否则读取系统用户配置目录下的 `brain/config.yaml`。环境变量覆盖文件，命令行参数优先。
- **仅用临时配置和测试凭据**。启动时会查找现有 Go 版配置，试用时请显式指定测试文件。明文只允许 `http://127.0.0.1:端口`。HTTPS 使用系统信任根，不跟随重定向。
- 默认构建采用 Blood HTTP 与 AWS-LC。精简构建通过 C 接口复用 libcurl 或 Windows WinHTTP，具体要求及六平台结果见[体积与依赖](docs/size.md)。
- 尚未接入 stdin、附件、心跳和中断恢复。其他命令及正式安装升级路径继续使用 Go 版。
- 使用 [Blood v0.0.30](https://github.com/anomalyco/blood/releases/tag/v0.0.30) 的实验工具链。上游尚未保证向后兼容，且明确警告 TLS 和加密绑定未经审计。请勿用于生产。

## 构建和验收

使用 [Anomaly Blood 0.0.30](https://github.com/anomalyco/blood/releases/tag/v0.0.30)。Linux x86-64 需要 Clang 16+，本机验证使用 Clang 19。验收另需 Python 3.10+ 和根项目指定的 Go 版本。首次解析依赖需要访问 GitHub。

在仓库根目录执行以下命令。

```sh
./blood/verify.sh
# 同时验证 Linux amd64 精简版，需 libcurl 开发头文件和运行库
BRAIN_TEST_SLIM=1 ./blood/verify.sh
# 已准备交叉编译 SDK 时可运行
./blood/tools/cross.sh
```

脚本检查 Blood 源码、运行单测、构建两个 CLI，然后用同一个本机假网关分别调用它们。产物放在 `blood/bin/`，不会覆盖已安装的 brain。只构建 Blood 版可在本目录执行以下命令。

```sh
mkdir -p bin
./bloodw build -o bin/brain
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

[测试程序](tests/contract.py) 用临时 HOME 和空白凭据环境启动 CLI，注入假密钥和本机随机端口，两版均通过临时配置关闭重试。请求按路径、头和解析后的 JSON 比较。响应按退出码、正文换行和 JSON 比较，耗时只校验类型和范围，错误消息只检查非空。两版都不能输出测试密钥。

- 17 种 SSE 正例，包括 BOM、CRLF、无空行、多行嵌套对象和末事件直接 EOF。假网关按 7 字节发送 HTTP 分块。
- 首段输出交付后才允许网关发送结束块。缺少 finish_reason 时，默认输出丢弃半截正文，流式输出保留已经交付的部分。
- 测试鉴权失败、限流、上游错误、流内错误、超时，以及参数错误和干跑零请求。在 Linux 下另用 /dev/full 检查 stdout 写失败时的退出码。
- 单独复跑某项可在本目录执行 `python3 tests/contract.py bin/brain-go bin/brain Contract.test_incremental`。当前脚本依赖可监听管道的 POSIX 环境。

[故障转移测试](tests/fallback.py) 另行开启重试并记录每次请求的真实模型、路径和鉴权头。逐项对照配置覆盖、错误 YAML、404 切换、500 退避、429 超预算、鉴权中止和流式输出后禁止重放。

## TLS 1.3 验收

在支持 bubblewrap 的 Debian Linux 上，安装 OpenSSL 和 bubblewrap 后，可在仓库根目录执行 `BRAIN_TEST_TLS=1 ./blood/verify.sh`。脚本在临时目录创建 CA、服务端证书及私钥，逐个测试 Go 和 Blood 的原始可执行文件。只在测试子进程中将临时 CA 只读挂载到 Debian 的证书路径。系统证书库不变，测试结束后临时文件自动清理。

[验收脚本](tests/tls.py) 要求使用系统根连接未知 CA 失败，信任测试 CA 且域名匹配时收到一次 POST，信任测试 CA 但域名错误时仍失败。两种失败场景均不得收到 HTTP 请求。另对 Blood 版发送指向明文地址的 307 重定向，要求返回上游错误且明文监听端收到零次连接。
