#!/bin/sh
# 在独立目录运行，避免污染 Go 版的发布目标。
set -eu
cd "$(dirname "$0")"
mkdir -p bin
./bloodw --version
./bloodw check
./bloodw test
./bloodw build -o bin/brain
(cd .. && CGO_ENABLED=0 go build -trimpath -ldflags '-s -w' -o blood/bin/brain-go .)
python3 tests/contract.py bin/brain-go bin/brain
if [ "${BRAIN_TEST_TLS:-0}" = 1 ]; then
    python3 tests/tls.py bin/brain-go
    python3 tests/tls.py bin/brain --no-downgrade
fi
