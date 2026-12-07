#!/usr/bin/env bash
set -euo pipefail
port_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
mkdir -p "$port_root/logs"
port_state=$(mktemp -d "$port_root/logs/gameplay-save-XXXXXX")
port_snapshots=()
for port_frame in 2699 4199 7999 8045 8199 8220 8299 8310 8499; do
    port_snapshots+=(--dump-frame-json "$port_frame")
done
for port_frame in 2699 4199 8045 8310 8499; do
    port_snapshots+=(--screenshot-at-frame "$port_frame")
done
echo "Gameplay replay and isolated saves: $port_state"
port_status=0
timeout 60s bash "$port_root/tools/run-linux.sh" --headless --seed 12345 \
    --save-folder "$port_state" --exit-at-frame 8500 \
    --playback-inputs "$port_root/tests/inputs/new-game-movement.json" \
    --dump-frame-json-file "$port_state/state-%d.json" \
    --screenshot "$port_state/frame-%d.png" "${port_snapshots[@]}" \
    > "$port_state/run.log" 2>&1 || port_status=$?
if [[ $port_status -ne 0 ]]; then
    tail -20 "$port_state/run.log"
    echo "FAIL: process status $port_status; inspect $port_state/run.log" >&2
    exit 1
fi
python3 "$port_root/tools/verify-gameplay-smoke.py" "$port_state"
