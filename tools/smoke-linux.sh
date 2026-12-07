#!/usr/bin/env bash
set -euo pipefail
port_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
port_frames=${PORT_TEST_FRAMES:-900}
if [[ ! $port_frames =~ ^[1-9][0-9]*$ ]]; then
    echo 'PORT_TEST_FRAMES must be a positive integer' >&2
    exit 2
fi
mkdir -p "$port_root/logs"
port_state=$(mktemp -d "$port_root/logs/smoke-save-XXXXXX")
port_log="$port_state/run.log"
port_status=0
timeout 60s bash "$port_root/tools/run-linux.sh" --headless \
    --save-folder "$port_state" --exit-at-frame "$port_frames" \
    --screenshot "$port_state/frame.png" --screenshot-at-frame "$((port_frames - 1))" \
    > "$port_log" 2>&1 || port_status=$?
echo "Log and isolated saves: $port_state"
tail -15 "$port_log"
if [[ $port_status -ne 0 ]] || rg -q 'Error:|Unhandled.*opcode' "$port_log"; then
    echo "FAIL: startup/runtime errors (process status $port_status). No playable/MSIX approval." >&2
    exit 1
fi
if ! rg -q "Exiting at frame $port_frames " "$port_log"; then
    echo 'FAIL: frame target not reached' >&2
    exit 1
fi
echo "PASS: $port_frames frames only; gameplay, audio and Xbox still require separate tests."
