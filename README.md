# Metroid Prime Origins — experimental UWP port

Experimental source for adapting a GameMaker VM build of Metroid Prime Origins
to Windows UWP and Xbox Dev Mode, using the
[Butterscotch runner](https://github.com/ButterscotchRunner/Butterscotch).

## Status

The project includes Linux gameplay work and an experimental x64 UWP package
path. The MSIX was checked structurally with a development signature, but
activation, graphics, audio, controller behavior, and performance have not
been validated on Windows or Xbox. Treat this as an experiment, not a finished
port.

## Game files

This repository contains no executable, data.win, soundtrack, or other
proprietary game data. Supply your own legally obtained VM build in the ignored
local game/ folder. The asset preflight expects game/data.win and external music
under game/BGM/. Keep downloaded archives, extracted data, logs, build outputs,
signing keys, and generated packages out of Git.

This project does not host or link to game downloads. Asset hashes are generated
locally by the preflight tool and are not committed.

## Source and dependencies

- vendor/Butterscotch/ is the runner source with UWP and compatibility changes;
  its upstream license and notices are retained.
- tools/ contains build, packaging, and local asset inspection helpers.
- packaging/uwp/ contains the experimental package manifest.
- assets/branding/ contains package branding.

UWP cross-compilation needs the matching Windows SDK/UWP sysroot, SDL3-UWP,
Mesa-UWP, DXIL runtimes, and VCLibs package. Build scripts accept local paths
so they can be configured for a developer's own environment.

A successful Linux build or MSIX structure check does not prove that the game
runs on a Windows or Xbox device. This is an independent community experiment
and is not affiliated with Nintendo, Retro Studios, Microsoft, or the original
game authors.
