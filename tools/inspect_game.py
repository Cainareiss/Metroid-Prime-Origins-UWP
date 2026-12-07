#!/usr/bin/env python3
"""Read-only asset/VM preflight; never modifies the user's original game."""
import argparse
import hashlib
import json
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inspect(game):
    config = json.loads((ROOT / "project.json").read_text(encoding="utf-8"))
    path = game / "data.win"
    blob = path.read_bytes()
    if len(blob) < 8 or blob[:4] != b"FORM":
        raise ValueError("Expected GameMaker FORM data.win, not an EXE or ARM runner")
    limit = struct.unpack_from("<I", blob, 4)[0] + 8
    if limit != len(blob):
        raise ValueError("Invalid FORM size")
    chunks = {}
    cursor = 8
    while cursor < limit:
        if cursor + 8 > limit:
            raise ValueError("Truncated chunk header")
        name = blob[cursor:cursor + 4].decode("ascii")
        length = struct.unpack_from("<I", blob, cursor + 4)[0]
        start, end = cursor + 8, cursor + 8 + length
        if end > limit or name in chunks:
            raise ValueError(f"Invalid/duplicate chunk {name}")
        chunks[name] = (start, length)
        cursor = end

    def count(name):
        if name not in chunks or chunks[name][1] < 4:
            raise ValueError(f"Missing/empty {name} chunk")
        return struct.unpack_from("<I", blob, chunks[name][0])[0]

    if count("CODE") == 0:
        raise ValueError("No executable VM bytecode: YYC assets alone are not supported")
    if "GEN8" not in chunks or chunks["GEN8"][1] < 2:
        raise ValueError("Missing GEN8")
    wad = blob[chunks["GEN8"][0] + 1]
    if wad != 17:
        raise ValueError(f"Unexpected WAD version {wad}")
    music = sorted((game / "BGM").glob("*.ogg"))
    if len(music) != config["expected_external_music_files"]:
        raise ValueError(f"Expected 54 BGM files, found {len(music)}")
    assets = [path, *music]
    for name in ("gamecontrollerdb.txt", "controllerblacklist.csv", "controllertypes.csv",
                 "options.ini", "licenses.txt", "input_license.txt", "scribble_license.txt", "sdl2.txt"):
        asset = game / name
        if not asset.is_file():
            raise ValueError(f"Missing required support/license file: {name}")
        assets.append(asset)
    return {
        "title": config["title"], "build": config["game_version"], "wad_version": wad,
        "rooms": count("ROOM"), "code_entries": count("CODE"), "sprites": count("SPRT"),
        "objects": count("OBJT"), "shaders": count("SHDR"), "fonts": count("FONT"),
        "texture_pages": count("TXTR"), "external_music_files": len(music),
        "chunks": list(chunks),
        "assets": [{"path": p.relative_to(game).as_posix(), "bytes": p.stat().st_size,
                    "sha256": digest(p)} for p in assets],
        "warning": "Asset validation is not a gameplay or Xbox compatibility certification"
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, default=ROOT / "game")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    try:
        result = inspect(args.game.resolve())
    except (OSError, ValueError) as exc:
        parser.exit(1, f"Asset preflight FAILED: {exc}\n")
    output = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(output, encoding="utf-8")
        print(f"Verified {result['rooms']} rooms, {result['external_music_files']} music files; {args.output}")
    else:
        print(output, end="")


if __name__ == "__main__":
    main()
