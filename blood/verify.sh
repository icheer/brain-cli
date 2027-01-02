#!/bin/sh
# 在独立目录运行，避免污染 Go 版的发布目标。
set -eu
cd "$(dirname "$0")"
mkdir -p bin
./bloodw --version
./bloodw check --frozen
./bloodw test --frozen
./bloodw build --frozen -o bin/brain
(cd .. && CGO_ENABLED=0 go build -trimpath -ldflags '-s -w' -o blood/bin/brain-go .)
set -- bin/brain
if [ "${BRAIN_TEST_SLIM:-0}" = 1 ]; then
    ./slim/build.sh
    set -- "$@" bin/brain-slim
fi
if [ "${BRAIN_TEST_TLS:-0}" = 1 ]; then
    python3 tests/tls.py bin/brain-go
fi
for candidate do
    python3 tests/contract.py bin/brain-go "$candidate"
    python3 tests/fallback.py bin/brain-go "$candidate"
    python3 tests/commands.py bin/brain-go "$candidate"
    if [ "${BRAIN_TEST_TLS:-0}" = 1 ]; then
        python3 tests/tls.py "$candidate" --no-downgrade
        python3 tests/update.py "$candidate"
        if [ "$candidate" = bin/brain-slim ]; then python3 tests/proxy.py "$candidate"; fi
    fi
done
