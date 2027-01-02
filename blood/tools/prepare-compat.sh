#!/usr/bin/env bash
# 仅构建机执行。在独立缓存中准备静态归档和对应源包，不向主机安装软件。
set -euo pipefail
cd "$(dirname "$0")"
inputs=$PWD/glibc-inputs.sha256
dir=${BRAIN_COMPAT_SDK:-${XDG_CACHE_HOME:-$HOME/.cache}/brain-blood/compat}
mkdir -p "$dir"
cd "$dir"
while read -r hash name; do
    if ! echo "$hash  $name" | sha256sum -c --status; then
        curl -fsSL "https://deb.debian.org/debian/pool/main/g/glibc/$name" -o "$name"
    fi
done < "$inputs"
sha256sum -c "$inputs"
dpkg-deb -x libc6-dev_2.36-9+deb12u14_arm64.deb armdev
