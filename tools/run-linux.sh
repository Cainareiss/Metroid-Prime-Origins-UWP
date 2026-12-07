#!/usr/bin/env bash
set -euo pipefail
port_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
python3 "$port_root/tools/inspect_game.py" --output "$port_root/game-assets.lock.json"
if [[ ! -x "$port_root/build-linux/butterscotch" ]]; then
    bash "$port_root/tools/build-linux.sh"
fi
mkdir -p "$port_root/state/manual"
cd "$port_root/game"
port_tools=()
if command -v dev >/dev/null 2>&1; then
    port_tools=(dev)
fi
exec "${port_tools[@]}" "$port_root/build-linux/butterscotch" data.win \
    --os-type windows --lazy-textures --save-folder "$port_root/state/manual" \
    --disable-log-colours "$@"
