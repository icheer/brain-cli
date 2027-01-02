#!/bin/sh
# 分别验收默认构建和可选的 slim 构建。
set -eu
cd "$(dirname "$0")"
mkdir -p bin
./bloodw --version
./bloodw check --frozen
./bloodw test --frozen
./bloodw build --frozen -o bin/brain
set -- bin/brain
if [ "${BRAIN_TEST_SLIM:-0}" = 1 ]; then
    ./slim/build.sh
    set -- "$@" bin/brain-slim
fi
for candidate do
    python3 tests/contract.py "$candidate"
    python3 tests/fallback.py "$candidate"
    python3 tests/commands.py "$candidate"
    if [ "${BRAIN_TEST_TLS:-0}" = 1 ]; then
        python3 tests/tls.py "$candidate" --no-downgrade
        python3 tests/update.py "$candidate"
        if [ "$candidate" = bin/brain-slim ]; then python3 tests/proxy.py "$candidate"; fi
    fi
done
