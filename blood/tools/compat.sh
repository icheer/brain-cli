#!/usr/bin/env bash
# Debian 12 x86_64 构建静态 PIE，目标机无需 libcurl 或动态加载器。
set -euo pipefail
cd "$(dirname "$0")/.."
export BRAIN_CROSS_SDK=${BRAIN_CROSS_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/cross}
sdk=${BRAIN_COMPAT_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/compat}
export BLOOD_CPU=generic BLOOD_JOBS=${BLOOD_JOBS:-2}
llvm=${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/0.0.30/llvm/usr
if [[ -x $llvm/bin/clang-19 ]]; then
    export PATH="$llvm/lib/llvm-19/bin:$PATH"
    export LD_LIBRARY_PATH="$llvm/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
prefix=$(mktemp -d)
trap 'rm -rf "$prefix"' EXIT
mkdir -p "$prefix/bin" "$prefix/lib" bin/matrix
# Blood 会按编译器前缀验证外部包使用的系统头文件。
ln -s "$(dirname "$(clang -print-resource-dir)")" "$prefix/lib/clang"
ln -s "$BRAIN_CROSS_SDK/arm/usr/aarch64-linux-gnu/include" "$prefix/include"
cp tools/compat-clang "$prefix/bin/"
export BLOOD_CC="$prefix/bin/compat-clang"
if [[ $# == 0 ]]; then set -- amd64 arm64; fi
for arch do
    case "$arch" in
        amd64) triple=x86_64
            [[ $(dpkg-query -W -f='${Version}' libc6-dev:amd64) == 2.36-9+deb12u14 ]] || {
                echo "match libc6-dev to the published source in glibc-inputs.sha256" >&2
                exit 1
            } ;;
        arm64) triple=aarch64
            export BRAIN_ARM_LIB=$sdk/armdev/usr/lib/aarch64-linux-gnu
            test -r "$BRAIN_ARM_LIB/libc.a" ;;
        *) echo "unknown architecture: $arch" >&2; exit 1 ;;
    esac
    out="bin/matrix/compat-linux-$arch"
    ./bloodw build --target "$triple-unknown-linux-gnu" --release --opt z --lto full --frozen -o "$out"
    if readelf -l "$out" | grep INTERP || readelf -d "$out" | grep NEEDED; then
        echo "compat must be static" >&2
        exit 1
    fi
    file "$out"
done
