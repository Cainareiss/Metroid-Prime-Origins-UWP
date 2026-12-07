#!/usr/bin/env python3
"""Cross-build the experimental UWP host.

Provide an x64 UWP sysroot and SDL3-UWP build. This compiles only; packaging and
Windows/Xbox execution are separate steps.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SYSROOT = Path(os.environ.get("METROID_UWP_SYSROOT", ROOT / "build-uwp-deps/sysroot22621"))
DEFAULT_SDL = ROOT / "build-uwp-deps/SDL3-UWP-3.4.20"
DEFAULT_OUTPUT = ROOT / "build-uwp-linux"


def sha256(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check_appcontainer_pe(path):
    data = path.read_bytes()
    if len(data) < 128 or data[:2] != b"MZ":
        raise ValueError("CMake output is not a Windows PE executable")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("Malformed PE header")
    machine = struct.unpack_from("<H", data, pe + 4)[0]
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    subsystem, flags = struct.unpack_from("<HH", data, optional + 68)
    if machine != 0x8664 or magic != 0x20B:
        raise ValueError("Expected x64 PE32+")
    if subsystem != 2 or not flags & 0x1000:
        raise ValueError("Expected Windows GUI AppContainer executable")
    return data


def run(command, log_path, cwd):
    result = subprocess.run(command, cwd=cwd, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text(result.stdout, encoding="utf-8")
    if result.returncode:
        tail = "\n".join(result.stdout.splitlines()[-100:])
        raise RuntimeError(f"Command failed ({result.returncode}): {' '.join(command)}\n{tail}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sysroot", type=Path, default=DEFAULT_SYSROOT)
    parser.add_argument("--sdl-root", type=Path, default=DEFAULT_SDL)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    if not 1 <= args.jobs <= 8:
        parser.error("--jobs must be between 1 and 8")
    for tool in ("cmake", "ninja", "clang-cl-18", "lld-link", "llvm-lib-18"):
        if not shutil.which(tool):
            parser.error(f"Required tool is unavailable: {tool}; use distrobox dev-ports")
    sysroot = args.sysroot.resolve()
    sdl_root = args.sdl_root.resolve()
    output = args.output.resolve()
    for path in (sysroot / "crt/lib/store-x64/msvcrt.lib",
                 sdl_root / "include/SDL3/SDL.h", sdl_root / "lib/SDL3.lib",
                 sdl_root / "bin/SDL3.dll"):
        if not path.is_file():
            parser.error(f"Missing UWP build input: {path}")

    output.mkdir(parents=True, exist_ok=True)
    build = output / "cmake"
    logs = output / "logs"
    configure = [
        "cmake", "-S", str(ROOT / "vendor/Butterscotch"), "-B", str(build),
        "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-U", "CMAKE_EXE_LINKER_FLAGS", "-U", "CMAKE_SHARED_LINKER_FLAGS",
        f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'tools/uwp-clang-toolchain.cmake'}",
        f"-DMETROID_UWP_SYSROOT={sysroot}",
        "-DPLATFORM=cli", "-DBACKEND=sdl3", "-DAUDIO_BACKEND=miniaudio",
        "-DVIDEO_BACKEND=none", "-DBUTTERSCOTCH_UWP=ON",
        "-DBUTTERSCOTCH_UWP_CPPWINRT_ENTRY=ON",
        "-DBUTTERSCOTCH_REVAMPED_COMPAT=OFF",
        "-DBUTTERSCOTCH_RUNTIME_TESTS=OFF",
        f"-DBUTTERSCOTCH_SDL3_ROOT={sdl_root}",
        f"-DBUTTERSCOTCH_SDL3_INCLUDE_DIR={sdl_root / 'include'}",
        f"-DBUTTERSCOTCH_SDL3_LIBRARY_DIR={sdl_root / 'lib'}",
        "-DENABLE_LEGACY_GL=OFF", "-DENABLE_MODERN_GL=ON",
        "-DENABLE_FMOD=OFF", "-DENABLE_PHYSICS=OFF",
        "-DENABLE_VM_TRACING=OFF", "-DENABLE_VM_GML_PROFILER=OFF",
        "-DENABLE_VM_OPCODE_PROFILER=OFF", "-DENABLE_VM_STUB_LOGS=ON",
    ]
    run(configure, logs / "configure.log", ROOT)
    run(["cmake", "--build", str(build), "--target", "butterscotch",
         "--parallel", str(args.jobs)], logs / "build.log", ROOT)

    executable = build / "butterscotch.exe"
    data = check_appcontainer_pe(executable)
    published = output / "MetroidPrimeOrigins.exe"
    shutil.copy2(executable, published)
    shutil.copy2(sdl_root / "bin/SDL3.dll", output / "SDL3.dll")
    report = {
        "executable": str(published),
        "sha256": hashlib.sha256(data).hexdigest(),
        "architecture": "x64",
        "appContainer": True,
        "subsystem": "Windows GUI",
        "sdl": "SDL3-UWP 3.4.20",
        "windowsOrXboxExecuted": False,
        "logs": str(logs),
    }
    (output / "build-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"Built experimental UWP host: {published}")
    print(f"SHA256: {report['sha256']}")
    print("This does not validate activation, graphics, audio, or controller behavior on Xbox.")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError, OSError, ValueError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
