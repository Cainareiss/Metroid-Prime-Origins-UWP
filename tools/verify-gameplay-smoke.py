#!/usr/bin/env python3
"""Check the original game's startup and input replay; not an Xbox certification."""
import argparse
import json
import math
from pathlib import Path
import re


def verify(folder):
    frames = (2699, 4199, 7999, 8045, 8199, 8220, 8299, 8310, 8499)
    states = {}
    for frame in frames:
        states[frame] = json.loads((folder / f"state-{frame}.json").read_text())
        if states[frame]["frame"] != frame:
            raise ValueError(f"Incorrect frame in state-{frame}.json")
    if states[2699]["room"]["name"] != "rm_Title":
        raise ValueError("Title screen not reached")
    if states[4199]["room"]["name"] != "rm_Intro_0":
        raise ValueError("New Game did not reach the original intro")
    players = {}
    for frame in frames[2:]:
        state = states[frame]
        if state["room"]["name"] != "fri_Exterior_Docking_Hangar":
            raise ValueError(f"Unexpected room at frame {frame}")
        player = [i for i in state["instances"] if i["objectName"] == "obj_samus"]
        if len(player) != 1:
            raise ValueError(f"Expected one Samus at frame {frame}, got {len(player)}")
        players[frame] = player[0]
        if state["globalVariables"]["cutscene"] != 0:
            raise ValueError(f"Cutscene/spike respawn still active at frame {frame}")
        if any(i["objectName"] == "obj_spike_transition" for i in state["instances"]):
            raise ValueError(f"Samus fell through the floor at frame {frame}")
        if not any(i["objectName"] == "obj_HUD" for i in state["instances"]):
            raise ValueError(f"HUD missing at frame {frame}")
        if not all(math.isfinite(player[0][axis]) for axis in ("x", "y")):
            raise ValueError("Invalid player coordinates")
    if players[8045]["x"] <= players[7999]["x"] + 5:
        raise ValueError("Right arrow did not move right")
    if abs(players[8199]["x"] - players[8045]["x"]) > 0.1:
        raise ValueError("Player kept walking after releasing right")
    if players[8220]["x"] >= players[8199]["x"] - 5:
        raise ValueError("Left arrow did not move left")
    if abs(players[8299]["x"] - players[8220]["x"]) > 0.1:
        raise ValueError("Player kept walking after releasing left")
    if players[8310]["y"] >= players[8299]["y"] - 5:
        raise ValueError("Space did not jump")
    if not players[8499]["selfVariables"]["grounded"]:
        raise ValueError("Player failed to land")
    if not players[8499]["selfVariables"]["can_move"]:
        raise ValueError("Player is still locked")
    if not (folder / "Samus A.NUT").is_file():
        raise ValueError("Arrival did not write a save")
    # Captures are retained for visual inspection; existence is not pixel-perfect
    # approval. Movement/collision assertions above are independent of rendering.
    for frame in (2699, 4199, 8045, 8310, 8499):
        capture = folder / f"frame-{frame}.png"
        with capture.open("rb") as stream:
            if stream.read(8) != b"\x89PNG\r\n\x1a\n":
                raise ValueError(f"Invalid screenshot: {capture.name}")
    log = (folder / "run.log").read_text(errors="replace")
    if "Exiting at frame 8500 " not in log:
        raise ValueError("Run did not finish at frame 8500")
    if re.search(r"Error:|Unknown function|Unhandled.*opcode|AddressSanitizer", log):
        raise ValueError("Runtime error reported; inspect run.log")
    connections = re.findall(r"Game: Input: Gamepad\s*(\d+)\s*connected", log)
    if len(connections) != len(set(connections)):
        raise ValueError("Repeated gamepad registrations (keep controllers connected during replay)")
    print("PASS: title -> intro -> hangar; save written; right/left/release/jump/landing.")
    print(f"Gamepads registered: {len(connections)}. Screenshots: {folder}")
    print("Headless uses no-op audio: audio timing, physical controls and Xbox remain separate tests.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    try:
        verify(args.folder)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(1, f"FAIL: {exc}\n")
