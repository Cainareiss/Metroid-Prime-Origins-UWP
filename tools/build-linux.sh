#!/usr/bin/env bash
set -euo pipefail
port_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
port_tools=()
if ! command -v cmake >/dev/null 2>&1; then
    if command -v dev >/dev/null 2>&1; then
        port_tools=(dev)
    else
        echo 'Install CMake, Ninja, a C/C++ compiler, SDL2 development files and zlib.' >&2
        exit 1
    fi
fi
port_build="$port_root/build-linux"
port_options=(-DCMAKE_BUILD_TYPE=RelWithDebInfo -DBACKEND=sdl2 -DAUDIO_BACKEND=miniaudio
    -DENABLE_VM_TRACING=ON -DBUTTERSCOTCH_RUNTIME_TESTS=OFF)
if [[ ${1:-} == --tests ]]; then
    port_build="$port_root/build-tests"
    port_options=(-DCMAKE_BUILD_TYPE=Debug -DBACKEND=noop -DAUDIO_BACKEND=none
        -DBUTTERSCOTCH_RUNTIME_TESTS=ON -DENABLE_ASAN=ON -DENABLE_FMOD=OFF
        -DENABLE_PHYSICS=OFF -DENABLE_VM_TRACING=OFF)
elif [[ $# -ne 0 ]]; then
    echo 'Usage: bash tools/build-linux.sh [--tests]' >&2
    exit 2
fi
"${port_tools[@]}" cmake -S "$port_root/vendor/Butterscotch" -B "$port_build" -G Ninja \
    -DVIDEO_BACKEND=none -DBUTTERSCOTCH_REVAMPED_COMPAT=OFF \
    -DENABLE_VM_GML_PROFILER=OFF -DENABLE_VM_STUB_LOGS=ON -DENABLE_LEGACY_GL=OFF "${port_options[@]}"
"${port_tools[@]}" cmake --build "$port_build" -j "${PORT_BUILD_JOBS:-2}"
if [[ ${1:-} == --tests ]]; then
    "${port_tools[@]}" "$port_build/butterscotch"
fi
