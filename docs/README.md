# nnnix documentation

Start with [building and running](../README.md#building-and-running) for the
toolchain, hardware wiring and first flash. Use the guides below for day-to-day
operation. Dated reports record specific builds, not guarantees about the
current firmware.

## Use the system

| Guide | Covers |
| --- | --- |
| [User environment](USER_ENV.md) | Shell, scripts, jobs, editor, file transfer, networking, launcher and games |
| [Firmware and testing](OPERATIONS.md) | Standard vs. Diagnostic, APROM and LDROM, safe board setup, host tests vs. board tests |
| [SDK](../sdk/README.md) | Build an NXE program and use the nnnix ABI |
| [File fonts](FONTS.md) | Build and install NNF fonts for SDK programs |
| [NNV](NNV.md) | Convert images and video, optionally with buzzer audio; format and playback |

For specific tasks: [run a program without keeping the shell](USER_ENV.md#running-without-a-shell),
[configure the network](USER_ENV.md#network), [transfer files](USER_ENV.md#http-file-transfer),
[play Vox](USER_ENV.md#vox-a-minecraft-18-client), or
[play a Slide chart](USER_ENV.md#slide-a-melody-game-for-a-slide-instrument).

## Design notes and measurements

| Topic | Notes |
| --- | --- |
| System milestones, hardware constraints and implementation choices | [Development plan](PLAN.md) |
| Follow-up review, fixes and verification | [Review of 614d1b9](REVIEW-614d1b9.md) |
| Vox protocol, rendering, RAM and XIP tradeoffs | [Minecraft plan](MINECRAFT_PLAN.md), [grayscale and texture work](VOX_GRAY_PLAN.md) |
| LCD grayscale and scan synchronization | [Grayscale experiments](GRAYSCALE.md), [graysync](GRAYSYNC.md) |

## Archived board runs and audits

| Date | Report | Evidence |
| --- | --- | --- |
| 2026-10-21 | [LCD write-order comparison](LCD_ORDER_2026-10-21.md) | [Logic captures and logs](lcd-order-2026-10-21/) |
| 2026-10-20 | [LCD timing and nanoDLA](LCD_TIMING_2026-10-20.md) | [Logic captures and logs](lcd-timing-2026-10-20/) |
| 2026-10-20 | [Grayscale experiments](GRAYSCALE.md) | [Sweeps and logs](gray-2026-10-20/) |
| 2026-10-20 | [File fonts](FONTS.md) | [Font tests and captures](fonts-2026-10-20/) |
| 2026-10-20 | [Second source audit](AUDIT_2026-10-20_ROUND2.md) | [Analyzer and board runs](audit-2026-10-20-round2/) |
| 2026-10-20 | [Standalone launch](LAUNCH_2026-10-20.md) | [Launch checks](launch-2026-10-20/) |
| 2026-10-20 | [First full source review](REVIEW_2026-10-20.md) | [Reproduction and verification logs](review-2026-10-20/) |

Scripts in these evidence directories are snapshots of their original test
setup. They can write to the board or network; use the current test instructions
rather than running them as a default smoke test.
