#!/usr/bin/env bash
# 在 Linux amd64 上执行完整的 Blood + slim 验收（BRAIN_TEST_SLIM=1 ./blood/verify.sh）：
# Blood 0.0.30 的 --frozen 仅校验本地缓存，首次运行须先按锁文件抓取依赖。
# 1. 网络阶段保留用户/环境代理设置并补充 NO_PROXY，预拉取锁定的 Blood 依赖与 Go 模块；
# 2. 验收阶段显式清除全部系统代理环境变量，防止本机 127.0.0.1 假网关被系统代理劫持。
set -euo pipefail

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
REPO_DIR="$(CDPATH='' cd -- "${SCRIPT_DIR}/../.." && pwd)"

cd "$REPO_DIR"

echo "=== Toolchain diagnostics ==="
./blood/bloodw --version
if [ -n "${BLOOD_CC:-}" ]; then
  "$BLOOD_CC" --version | head -n 1
elif command -v clang >/dev/null 2>&1; then
  clang --version | head -n 1
fi
go version
python3 --version

echo "=== Prefetch locked Blood & Go dependencies ==="
NO_PROXY="127.0.0.1,localhost,::1" \
no_proxy="127.0.0.1,localhost,::1" \
  bash -c 'cd "$1/blood" && ./bloodw pkg fetch' -- "$REPO_DIR"
NO_PROXY="127.0.0.1,localhost,::1" \
no_proxy="127.0.0.1,localhost,::1" \
  go mod download

echo "=== Run BRAIN_TEST_SLIM=1 ./blood/verify.sh (system proxy vars cleared) ==="
env \
  -u http_proxy -u https_proxy -u all_proxy \
  -u HTTP_PROXY -u HTTPS_PROXY -u ALL_PROXY \
  NO_PROXY="127.0.0.1,localhost,::1" \
  no_proxy="127.0.0.1,localhost,::1" \
  BRAIN_TEST_SLIM=1 \
  ./blood/verify.sh
