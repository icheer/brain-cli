#!/usr/bin/env bash
# 只解包本地输入。依赖和目录布局见 docs/size.md。
set -euo pipefail
inputs=$(realpath "${1:?usage: prepare-sdk.sh INPUT_DIRECTORY}")
sdk=${BRAIN_CROSS_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/cross}
dlltool=${DLLTOOL:-llvm-dlltool-14}
if [[ -e $sdk ]]; then
    echo "Refusing to replace existing SDK: $sdk" >&2
    exit 1
fi
mkdir -p "$(dirname "$sdk")"
stage=$(mktemp -d "$sdk.XXXXXX")
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage"/{arm,include,win64,win64a}
cp -a "$inputs/zig/ziglang" "$stage/zig"
cp "$inputs/libcurl.4.tbd" "$stage/"
for pkg in libc6-arm64-cross libc6-dev-arm64-cross linux-libc-dev-arm64-cross \
           libgcc-12-dev-arm64-cross libgcc-s1-arm64-cross; do
    dpkg-deb -x "$inputs/$pkg.deb" "$stage/arm"
done
dpkg-deb -x "$inputs/curlarm.deb" "$stage/curl"
dpkg-deb -x "$inputs/libcurl4-openssl-dev.deb" "$stage/headers"
cp -a "$stage/curl/usr/lib/aarch64-linux-gnu"/libcurl.so.4* "$stage/arm/usr/aarch64-linux-gnu/lib/"
cp -a "$stage/headers/usr/include/x86_64-linux-gnu/curl" "$stage/include/"
rm -rf "$stage/curl" "$stage/headers"
def=$stage/zig/lib/libc/mingw/lib-common/api-ms-win-core-synch-l1-2-0.def
"$dlltool" -m i386:x86-64 -d "$def" -l "$stage/win64/sync.lib"
"$dlltool" -m arm64 -d "$def" -l "$stage/win64a/sync.lib"
"$stage/zig/zig" build-lib "$stage/zig/lib/compiler_rt.zig" -target x86_64-windows-msvc \
    -O ReleaseSmall -femit-bin="$stage/win64/rt.lib"
mv -T "$stage" "$sdk"
