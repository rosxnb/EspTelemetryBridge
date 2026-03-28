#!/usr/bin/env bash
# Build both firmware images, the host C++ tests and the Python tests.
# Usage: tools/build_all.sh            (IDF_PATH must point at ESP-IDF v6.1, or export.sh already sourced)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

if ! command -v idf.py >/dev/null 2>&1; then
    : "${IDF_PATH:?set IDF_PATH or source esp-idf/export.sh first}"
    # shellcheck disable=SC1091
    source "$IDF_PATH/export.sh" >/dev/null
fi

echo "== host C++ tests"
cmake -S "$ROOT/tests/host" -B "$ROOT/build-host" -G Ninja >/dev/null
cmake --build "$ROOT/build-host"
ctest --test-dir "$ROOT/build-host" --output-on-failure

echo "== node_a (esp32c6)"
idf.py -C "$ROOT/node_a" build
echo "== node_b (esp32)"
idf.py -C "$ROOT/node_b" build

if [ -x "$ROOT/host/.venv/bin/pytest" ]; then
    echo "== host Python tests"
    (cd "$ROOT/host" && .venv/bin/pytest -q)
fi
echo "ALL OK"
