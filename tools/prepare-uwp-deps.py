#!/usr/bin/env python3
"""Fetch pinned SDL3-UWP and Mesa-UWP release assets with SHA-256 checks."""
import hashlib
import json
from pathlib import Path
import sys
import urllib.request
import zipfile


ROOT = Path(__file__).resolve().parents[1]
DEPS = ROOT / "build-uwp-deps"
DOWNLOADS = DEPS / ".downloads"
RELEASES = (
    {
        "archive": "SDL-UWP-3.4.20.zip",
        "url": "https://github.com/XboxEmulationHub/SDL3-uwp/releases/download/release-uwp-3.4.20/SDL-UWP.zip",
        "sha256": "9d34d50ea8d30226c5e0ba0aa2b525390a59accd04207470778fafb8e9844ec8",
        "destination": DEPS / "SDL3-UWP-3.4.20",
        "required": ("include/SDL3/SDL.h", "lib/SDL3.lib", "bin/SDL3.dll",
                     "licenses/SDL3/LICENSE.txt"),
    },
    {
        "archive": "Mesa-UWP-26.2.2.zip",
        "url": "https://github.com/XboxEmulationHub/mesa-uwp/releases/download/26.2.2/26.2.2.zip",
        "sha256": "7776e83908d21ac9a0886b99505e0cfc8c9e47bd55063969ee6095d60a995e0f",
        "destination": DEPS / "Mesa-UWP-26.2.2",
        "required": ("bin/opengl32.dll", "bin/libgallium_wgl.dll", "bin/z-1.dll",
                     "bin/libEGL.dll", "bin/libGLESv2.dll", "bin/libGLESv1_CM.dll"),
    },
)
MESA_LICENSES = (
    "Apache-2.0", "BSL-1.0", "GPL-1.0-or-later", "GPL-2.0-only",
    "MIT", "SGI-B-2.0", "exceptions/Linux-Syscall-Note",
)


def sha256(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def download(url, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = destination.with_suffix(destination.suffix + ".part")
    try:
        request = urllib.request.Request(url, headers={"User-Agent": "MetroidPrimeOrigins-UWP-build"})
        with urllib.request.urlopen(request, timeout=60) as response, temporary.open("wb") as stream:
            while True:
                block = response.read(1024 * 1024)
                if not block:
                    break
                stream.write(block)
        temporary.replace(destination)
    except Exception:
        temporary.unlink(missing_ok=True)
        raise


def safe_extract(archive, destination):
    destination.mkdir(parents=True, exist_ok=True)
    base = destination.resolve()
    with zipfile.ZipFile(archive) as package:
        for info in package.infolist():
            target = (destination / info.filename).resolve()
            if target != base and base not in target.parents:
                raise ValueError(f"Unsafe path in dependency archive: {info.filename}")
        package.extractall(destination)


def main():
    DOWNLOADS.mkdir(parents=True, exist_ok=True)
    verified = {}
    for release in RELEASES:
        archive = DOWNLOADS / release["archive"]
        if not archive.is_file():
            download(release["url"], archive)
        actual = sha256(archive)
        if actual != release["sha256"]:
            raise ValueError(f"SHA-256 mismatch for {release['archive']}: {actual}")
        if not all((release["destination"] / item).is_file() for item in release["required"]):
            safe_extract(archive, release["destination"])
        missing = [item for item in release["required"]
                   if not (release["destination"] / item).is_file()]
        if missing:
            raise ValueError(f"Dependency archive lacks expected files: {missing}")
        verified[release["archive"]] = actual

    license_root = DEPS / "licenses/Mesa-UWP-26.2.2"
    license_hashes = {}
    for name in MESA_LICENSES:
        url_path = name
        local_name = name.replace("/", "__") + ".txt"
        path = license_root / local_name
        if not path.is_file():
            download(
                f"https://raw.githubusercontent.com/XboxEmulationHub/mesa-uwp/26.2.2/licenses/{url_path}",
                path)
        if path.stat().st_size == 0 or path.stat().st_size > 256 * 1024:
            raise ValueError(f"Unexpected Mesa license file size: {path}")
        license_hashes[local_name] = sha256(path)
    sdl_license = DEPS / "SDL3-UWP-3.4.20/licenses/SDL3/LICENSE.txt"
    license_hashes["SDL3-LICENSE.txt"] = sha256(sdl_license)
    report = {
        "assets": verified,
        "licenses": license_hashes,
        "source": "XboxEmulationHub SDL3-UWP and Mesa-UWP release assets",
    }
    (DEPS / "dependency-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"SDL3-UWP 3.4.20 and Mesa-UWP 26.2.2 verified under {DEPS}")
    print(f"Verified release asset SHA-256: {json.dumps(verified, sort_keys=True)}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, urllib.error.URLError, zipfile.BadZipFile) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
