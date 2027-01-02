# Linux 兼容版与复现步骤

从 v0.14.1 起，Linux amd64 和 arm64 各有一个额外的 `_compat.tar.gz`，包内可执行文件仍叫 `brain`。兼容版使用 Blood HTTP、AWS-LC 和静态 glibc。它不要求系统提供动态加载器、libcurl 或 glibc。HTTPS 仍需受信任的 CA 证书和可用的 DNS。兼容版直接连接，不读取代理环境变量。使用非标准 NSS 模块的企业网络需要单独验证域名解析。

首次启动时，Unix 启动脚本依次选择可用的 curl、wget 或 Python 3 下载，另需 tar、gzip 和 SHA256 校验工具。校验 slim 后仅以 `--version` 预检。Linux 上加载失败时，使用同一份 SHA256SUMS 校验兼容包，再次预检，通过后才替换原文件。校验失败会中止。业务调用失败不会触发重新执行。手动安装时，用 `brain --version` 输出中的 `compat` 确认版本。

使用系统或自建镜像时可通过 `BRAIN_VERSION` 固定版本并设置受信任的 `BRAIN_RELEASE_BASE`，目录结构为 `<base>/v<版本>/SHA256SUMS` 及同级压缩包。

## 构建与重新链接

发布包附带 Brain、Blood、AWS-LC 和 glibc 的许可文件。兼容包静态链接 GNU C Library，遵循 GNU LGPL 2.1 或更新版本，允许替换库、修改和重新链接。对应的 glibc 源码及 Debian 修改随同一 Release 的 `glibc-source.tar` 单独提供，不参与自动下载。Brain 完整源码、构建脚本及依赖锁文件在对应 Git 标签中。可修改源代码或将下列构建使用的 libc 静态归档替换成自行构建的 ABI 兼容版本，再执行构建。

在 Debian 12 amd64 上准备 Blood 0.0.30、Clang 19、LLD 和 [交叉 SDK](size.md)。本次使用 libc6-dev 2.36-9+deb12u14，arm64 采用同一版本的 Debian 原生开发包。以下命令从仓库根目录执行。

```sh
./blood/tools/prepare-compat.sh
./blood/tools/compat.sh
BRAIN_MAX_BYTES=1500000 ./blood/tools/cross.sh
./blood/tools/package-release.sh 0.14.1
python3 blood/tests/bootstrap.py blood/bin/release/v0.14.1
```

`prepare-compat.sh` 将 glibc 源码和 arm64 开发包下载到用户缓存中并验证锁定的哈希。可设置 `BRAIN_COMPAT_SDK` 指定缓存目录。替换 arm64 库时修改该目录下的 `armdev/usr/lib/aarch64-linux-gnu/`。amd64 使用构建环境的 libc6-dev。升级 libc 时应一起更新工具链检查、输入清单及随包源码。发布前用 `readelf -l` 和 `readelf -d` 确认兼容版没有 INTERP 和 NEEDED，另在无 libcurl 的环境中运行启动、网络和回滚测试。示例中的 150 万字节仅用于本次发布，开发期默认体积目标仍为 100 万字节。
