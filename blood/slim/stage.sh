#!/bin/sh
# 从两种构建中复用同一份 Blood 业务代码。每个目标只装入一个传输实现。
set -eu
cd "$(dirname "$0")"
dest=${1:?need staging directory}
backend=${2:-curl}
for f in ../src/*.blood; do
    case "${f##*/}" in main.blood|transport_awslc.blood|*_tests.blood) continue ;; esac
    cp "$f" "$dest/"
done
cp ./*.blood package.lock "${backend}_shim.c" "$dest/"
if [ "$backend" = winhttp ]; then
    sed -i 's/curl_shim.c/winhttp_shim.c/' "$dest/package.blood"
fi
