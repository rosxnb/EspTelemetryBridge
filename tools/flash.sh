#!/usr/bin/env bash
# Flash one node from macOS.
#   tools/flash.sh a [PORT] [--monitor]    Node A (ESP32-C6)
#   tools/flash.sh b [PORT] [--monitor]    Node B (ESP32)
# Without PORT, the only /dev/cu.usb* device is used; with several boards attached, pass it.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

case "${1:-}" in
    a) proj=node_a ;;
    b) proj=node_b ;;
    *) echo "usage: $0 a|b [PORT] [--monitor]" >&2; exit 2 ;;
esac
shift

port=""
monitor=""
for arg in "$@"; do
    case "$arg" in
        --monitor) monitor=monitor ;;
        *) port="$arg" ;;
    esac
done

if [ -z "$port" ]; then
    ports=(/dev/cu.usb*)
    if [ ! -e "${ports[0]}" ]; then
        echo "no /dev/cu.usb* device found: is the board plugged in (data cable)?" >&2
        exit 1
    fi
    if [ "${#ports[@]}" -gt 1 ]; then
        echo "several ports found, pass one explicitly:" >&2
        printf '  %s\n' "${ports[@]}" >&2
        exit 1
    fi
    port="${ports[0]}"
fi

if ! command -v idf.py >/dev/null 2>&1; then
    : "${IDF_PATH:?set IDF_PATH or source esp-idf/export.sh first}"
    # shellcheck disable=SC1091
    source "$IDF_PATH/export.sh" >/dev/null
fi

echo "== flashing $proj on $port"
idf.py -C "$ROOT/$proj" -p "$port" flash $monitor
