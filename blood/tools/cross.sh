#!/usr/bin/env bash
# 在 Linux amd64 上复现六平台 slim 体积测试。SDK 的目录结构见 docs/size.md。
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
export BRAIN_CROSS_SDK=${BRAIN_CROSS_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/cross}
export BLOOD_CPU=generic
export BLOOD_JOBS=${BLOOD_JOBS:-3}
out=$root/bin/matrix
mkdir -p "$out"
if [[ $# == 0 ]]; then
    set -- linux-amd64 linux-arm64 darwin-amd64 darwin-arm64 windows-amd64 windows-arm64
fi
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
budget_failed=0
for variant do
    ext=
    case "$variant" in
        linux-amd64) target=host ;;
        linux-arm64) target=aarch64-unknown-linux-gnu ;;
        darwin-amd64) target=x86_64-apple-darwin ;;
        darwin-arm64) target=aarch64-apple-darwin ;;
        windows-amd64) target=x86_64-pc-windows-msvc; ext=.exe ;;
        windows-arm64) target=aarch64-pc-windows-msvc; ext=.exe ;;
        *) echo "unknown target: $variant" >&2; exit 1 ;;
    esac
    go="$out/go-$variant$ext"
    slim="$out/slim-$variant$ext"
    (cd ..; CGO_ENABLED=0 GOOS=${variant%-*} GOARCH=${variant#*-} go build -trimpath -ldflags '-s -w' -o "$go" .)
    if [[ $target == host ]]; then
        ./slim/build.sh
        cp bin/brain-slim "$slim"
    else
        if [[ ! -d $BRAIN_CROSS_SDK ]]; then echo "missing SDK: $BRAIN_CROSS_SDK" >&2; exit 1; fi
        backend=curl
        if [[ $variant == windows-* ]]; then backend=winhttp; fi
        dir=$stage/$backend
        if [[ ! -e $dir/package.blood ]]; then
            mkdir -p "$dir"
            ./slim/stage.sh "$dir" "$backend"
            # 由 cross-clang 提供目标平台的头文件和链接参数。
            sed -i 's/linux: Link/common: Link/; /lib_dirs:/d; /include_dirs:/d; /libs: /d' "$dir/package.blood"
        fi
        (cd "$dir"; BLOOD_CC="$root/tools/cross-clang" "$root/bloodw" build brain.main \
            --target "$target" --release --opt z --lto full --frozen -o "$slim")
    fi
    size=$(stat -c %s "$slim")
    if (( size > ${BRAIN_MAX_BYTES:-1000000} )); then
        echo "$variant: $size bytes exceeds size budget" >&2
        budget_failed=1
    fi
    stat -c '%n %s' "$go" "$slim"
    file "$slim"
done
exit "$budget_failed"
