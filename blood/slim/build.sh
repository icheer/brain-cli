#!/bin/sh
# 在临时目录装配 slim 包：
# - 复用 blood/src/ 下全部共享业务源码（exitcode/config/cli/wire/sse/transport/engine/app），零双份业务维护；
# - 编译期查找交叉 SDK、系统或本地解包的 <curl/curl.h>；
# - 运行期动态依赖系统 libcurl.so.4 与 glibc（不需要目标机安装 libcurl 开发包）。
set -eu

SLIM_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
BLOOD_DIR="$(CDPATH= cd -- "$SLIM_DIR/.." && pwd)"
BLOODW="$BLOOD_DIR/bloodw"
OUT="$BLOOD_DIR/bin/brain-slim"

if [ ! -x "$BLOODW" ]; then
    echo "error: missing executable $BLOODW" >&2
    exit 1
fi

# 1. 定位官方 <curl/curl.h>
CURL_INC=""
for cand in \
    "${BRAIN_CROSS_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/cross}/include" \
    /usr/include \
    /usr/include/x86_64-linux-gnu \
    "$BLOOD_DIR/bin/curl-dev/usr/include" \
    "$BLOOD_DIR/bin/curl-dev/usr/include/x86_64-linux-gnu"; do
    if [ -f "$cand/curl/curl.h" ]; then
        CURL_INC="$cand"
        break
    fi
done
if [ -z "$CURL_INC" ]; then
    echo "error: curl/curl.h not found in /usr/include or $BLOOD_DIR/bin/curl-dev/usr/include/x86_64-linux-gnu" >&2
    exit 1
fi

# 2. 定位系统运行时 libcurl.so.4
LIBCURL_SO=""
if command -v ldconfig >/dev/null 2>&1; then
    LIBCURL_SO="$(ldconfig -p 2>/dev/null | awk '/libcurl\.so\.4 \(.*x86-64/ {print $NF; exit}')"
fi
if [ -z "$LIBCURL_SO" ]; then
    for cand in /lib/x86_64-linux-gnu/libcurl.so.4 /usr/lib/x86_64-linux-gnu/libcurl.so.4 /usr/lib64/libcurl.so.4 /usr/lib/libcurl.so.4; do
        if [ -r "$cand" ]; then
            LIBCURL_SO="$cand"
            break
        fi
    done
fi
if [ -z "$LIBCURL_SO" ] || [ ! -r "$LIBCURL_SO" ]; then
    echo "error: libcurl.so.4 not found on system" >&2
    exit 1
fi

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/brain-blood-slim.XXXXXX")"
cleanup() {
    rm -rf "$STAGE"
}
trap cleanup EXIT

"$SLIM_DIR/stage.sh" "$STAGE"

# 3. 装配官方 curl 头文件到临时包内 vendor/include/curl/（普通文件副本，不改系统）
mkdir -p "$STAGE/vendor/include/curl"
cp -L "$CURL_INC"/curl/*.h "$STAGE/vendor/include/curl/"

# 4. 用 1 行 ld 链接脚本指向系统 libcurl.so.4（产出的 DT_NEEDED 仅为 libcurl.so.4）
mkdir -p "$STAGE/vendor/lib"
printf 'INPUT ( %s )\n' "$LIBCURL_SO" > "$STAGE/vendor/lib/libcurl.so"

mkdir -p "$BLOOD_DIR/bin"
(
    cd "$STAGE"
    "$BLOODW" check --all-errors --frozen
    BLOOD_CPU=generic "$BLOODW" build --release --opt z --lto full --frozen -o "$OUT"
)

if command -v strip >/dev/null 2>&1; then
    strip --strip-unneeded "$OUT" || true
fi

ls -lh "$OUT"
