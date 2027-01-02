# 精简版的体积和依赖

> 以下为 v0.14.0 发布前的历史数据。v0.14.1 新增 Linux 静态兼容版，现行构建和依赖见[兼容版说明](compat.md)。

2027-01-01 在 Debian 12 amd64 上实测。以需要随程序分发的未压缩字节数衡量，目标为每个平台 1,000,000 字节。当前假定目标机已经有兼容的系统库及 CA 证书。若还要分发这些文件，必须额外计入。SDK、编译器及测试工具只在构建机使用。

| 目标 | Go（字节） | Blood 精简版（字节） | gzip -9 后（字节） | 精简版运行验证 |
| --- | ---: | ---: | ---: | --- |
| Linux amd64 | 10,088,608 | 1,098,448 | 573,763 | Debian 12 本机 |
| Linux arm64 | 9,306,272 | 980,896 | 579,987 | QEMU 用户态与 Debian arm64 运行库 |
| macOS amd64 | 10,293,024 | 1,121,870 | 568,639 | 仅检查架构、格式和动态库 |
| macOS arm64 | 9,555,730 | 971,278 | 548,186 | 仅检查架构、格式和动态库 |
| Windows amd64 | 10,398,720 | 1,309,184 | 670,952 | Wine 8，测试目录只有 EXE |
| Windows arm64 | 9,443,328 | 1,107,456 | 596,661 | 仅检查架构、格式和导入表 |

本轮六个目标都包含十个命令。Linux arm64 和 macOS arm64 通过体积检查，另外四项超标。压缩列用 `gzip -n -9 -c "$file" | wc -c` 测量单个程序的传输体积，解压后才可执行。相同 Blood 业务代码在 Linux amd64 使用默认 AWS-LC 构建时为 5,632,456 字节，直接依赖 libc。两种构建的优化参数也不同。

## 依赖如何处理

- 两个版本将 Blood 业务代码及锁文件指定的官方 YAML 包编译进可执行文件。配置、请求构造、SSE 解析和输出都在 Blood 内完成。[ChatTransport 和 RawTransport](../src/transport.blood) 分别处理聊天流和普通请求。精简版通过[同一套 FFI](../slim/transport_curl.blood) 调用一个随程序编译的 C 适配器，无需执行 curl 命令。两套适配器都禁用环境代理和自动重定向。代理兼容性仍待验证。
- Linux 的 [curl 适配器](../slim/curl_shim.c) 动态链接 `libcurl.so.4` 和 `libc.so.6`。实测 Debian 12、glibc 2.36、libcurl 7.88.1（OpenSSL）。需要兼容的符号版本及传递依赖。可用 `ldd` 检查本地生成的产物。Debian 12 的精简镜像可能需要安装 `libcurl4` 和 `ca-certificates`。只装 curl 命令不能证明 ABI 匹配。当前文件不可直接用于纯 musl 环境。
- macOS 的 Mach-O 记录了 `/usr/lib/libcurl.4.dylib` 和 `/usr/lib/libSystem.B.dylib`。构建时使用链接存根，目标为 macOS 15。该存根无 `curl_multi_poll`，交叉驱动改用 `curl_multi_wait`。未做开发者签名、公证或真机验证。
- Windows 用[WinHTTP 适配器](../slim/winhttp_shim.c)，导入[系统 WinHTTP](https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpopen)、Kernel32、bcrypt、Winsock、同步 API 及 Universal CRT。无须分发 libcurl DLL，目标环境为现代 Windows。请求体按 [WinHttpSendRequest 约定](https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpsendrequest)保留到接收响应头后。Wine 8 在块结尾可能预读下一块，适配器在耗尽一块前先向解析器交付数据。仅用本文所述样本验证过。

## 可复现构建

本机已在 `${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/cross` 准备 SDK。交叉驱动依赖 Clang 19、LLD、Zig 0.14.1、Blood 0.0.30，Go 对照版为 1.27.3。[工具链入口](../bloodw) 和 Blood 依赖缓存均在构建机本地。首次运行需要从上游获取锁定依赖。

```sh
BRAIN_TEST_SLIM=1 BRAIN_TEST_TLS=1 ./blood/verify.sh
./blood/tools/cross.sh
# 也可以只构建指定目标
./blood/tools/cross.sh windows-amd64 windows-arm64
```

[构建脚本](../tools/cross.sh) 以 `CGO_ENABLED=0`、`-trimpath -ldflags '-s -w'` 构建 Go。精简版用 `--release --opt z`，全部目标使用 full LTO。Windows 通过 [Clang 驱动](../tools/cross-clang) 用 Zig/MinGW 链接 Blood 的 MSVC 目标对象。每个精简版文件默认检查 1,000,000 字节上限，超标时继续构建剩余目标，最后返回 1。可用 `BRAIN_MAX_BYTES` 调整体积上限。产物位于 `blood/bin/matrix/`，不会替换已安装的 brain。

在新机器上，可用 `BRAIN_CROSS_SDK=/新目录 ./blood/tools/prepare-sdk.sh /本地输入目录` 组装 SDK，后续构建需使用相同的 `BRAIN_CROSS_SDK`。脚本只解包本地输入，拒绝覆盖已有目录。输入清单如下。

- 用 `uv pip install --target /本地输入目录/zig ziglang==0.14.1` 准备 `zig/ziglang`。同时需要 `llvm-dlltool-14`（可用 `DLLTOOL` 指定）和 `dpkg-deb`。
- 从 Debian 12 获取以下交叉包并按包名重命名为 `包名.deb`。所需包为 `libc6-arm64-cross`、`libc6-dev-arm64-cross`、`linux-libc-dev-arm64-cross`、`libgcc-12-dev-arm64-cross`、`libgcc-s1-arm64-cross`。
- Debian 12 的 amd64 开发包命名为 `libcurl4-openssl-dev.deb`，arm64 的 libcurl4 运行库命名为 `curlarm.deb`。本次均使用 7.88.1-10+deb12u15。
- 从可用的 macOS SDK 取出 `usr/lib/libcurl.4.tbd`，放在输入目录根部。本次使用 [11.3 SDK 的链接存根](https://github.com/phracker/MacOSX-SDKs/blob/master/MacOSX11.3.sdk/usr/lib/libcurl.4.tbd)。SDK、第三方二进制和密钥均不进入仓库。

## 验证范围

Linux amd64 两种构建各通过 19 组跨命令、9 组聊天协议和 4 组配置与重试测试，并验证 TLS 信任、域名错误、拒绝 HTTPS 跳转到明文，以及隔离环境下的升级回滚。Linux arm64 在 QEMU 下通过 19+9+4 组。Windows amd64 在 Wine 下通过 12+8+4 组，使用临时目录映射配置与缓存路径，未覆盖原生 Windows 文件权限、编辑器、安装器、控制台信号等行为，也未运行 POSIX 专属的 `/dev/full` 用例。所有请求均发往本机模拟服务器。原生 Windows、macOS 和真实模型服务仍待验证。
