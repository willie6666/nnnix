# nnnix documentation

Start with [building and running](../README.md#building-and-running) for the
toolchain, hardware wiring and first flash.

## Using the system

| Guide | Covers |
| --- | --- |
| [User environment](USER_ENV.md) | Shell, scripts, jobs, editors, file transfer, networking, the launcher, games, Vox and Slide |
| [Firmware and testing](OPERATIONS.md) | Standard and Diagnostic firmware, installing and recovering, board tools, host and board tests |
| [SDK](../sdk/README.md) | Build an NXE program and use the nnnix ABI |
| [File fonts](FONTS.md) | Build and install NNF fonts for SDK programs |
| [NNV](NNV.md) | Convert pictures and videos, with buzzer sound; the format, `/dev/lcd` and `/dev/audio` |

For specific tasks: [run a program without keeping the shell](USER_ENV.md#running-without-a-shell),
[configure the network](USER_ENV.md#network), [transfer files](USER_ENV.md#http-file-transfer),
[install and play Vox](USER_ENV.md#vox-a-minecraft-18-client) or
[play a Slide chart](USER_ENV.md#slide-a-melody-game-for-a-slide-instrument).

## Design notes

| Topic | Notes |
| --- | --- |
| Four shades on the 1-bit LCD | [LCD grayscale](GRAYSCALE.md) |
| The Minecraft client: protocol, renderer, cache, test server | [Vox](VOX.md) |
| Optional Vox resources | [Terrain atlases and mobs](VOX_TERRAIN_ATLAS.md), [VXM1 model table](VOX_MODELS.md) |

Command help for the board's `help` command is in [`help/`](../help/); install
it with `tools/nnupdate.py --help-dir help` ([command help](USER_ENV.md#command-help)).
