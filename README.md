<p align="center"><img src="docs/banner.svg" alt="rd-recomp, native PC port" width="100%"></p>

<p align="center">A native Windows build of <b>Fire Emblem: Radiant Dawn</b>, made on your PC from <b>your own disc</b>.<br>
No emulator to configure, and no game files in this repository.</p>

> **Work in progress.** The port itself is playable, but this setup has not yet been run from start to finish
> on Windows. See [Status](#status).

## Features

- **Widescreen**, fullscreen and high resolutions, 60 frames per second on a fast PC
- **Port menu** (F1) drawn with the game's own art, made from your disc
- **Saving and loading**
- Controller support with button remapping and hold-to-fast-forward
- Skips the Wii Remote warning screens

## What you need

- 64-bit Windows 10 or 11
- A disc image of the **USA** release (`RFEE01`) that you made from your own copy: `.iso`, `.wbfs`, `.rvz` or `.ciso`
- A graphics card with Vulkan support, and a processor with fast single-core speed
- A controller (Xbox, PlayStation or GameCube style). The Wii Remote is not supported.
- About 20 GB of free space and an internet connection

## Install

1. Download this repository (**Code > Download ZIP**) and unzip it to a short path such as `C:\rd`.
2. Double-click `setup.cmd`.
3. Pick your disc image.
4. Press **Install** if any build tools are missing (Git, Python, Visual Studio C++ Build Tools).
5. Press **Build**, then **Play**.

The first build is long, often **45 minutes or more**: the game's code is translated and compiled on your PC.
Later launches start right away.

## Status

| Part | State |
| --- | --- |
| Gameplay, sound, saving and loading | Played on Windows; only the early chapters so far |
| Setup script and window | Not yet tested |
| Speed | About 60 fps in most scenes; busy ones can dip to about 45 |
| Port menu options | Not all checked one by one |

Known issues: a rare graphics crash has not been tracked down. HD textures and movies are not part of this
version, so the movies look as blocky as they do on the disc.

## How it works

The game's PowerPC code is translated to C++ with [NWiiRecomp](https://github.com/BlackLineInteractive/NWiiRecomp)
and compiled for your PC. Graphics go through [Aurora](https://github.com/encounter/aurora).
The changes to both are in [`patches/`](patches), and the port's own code is in [`aurora_port/`](aurora_port).

## Credits and license

Built on NWiiRecomp by Volodymyr Vovchok (BlackLine Interactive) and Aurora by Luke Street.
Setup also downloads [decomp-toolkit](https://github.com/encounter/decomp-toolkit).

**Non-commercial use only.** See [`NOTICE`](NOTICE).

Not affiliated with or endorsed by Nintendo or Intelligent Systems.
