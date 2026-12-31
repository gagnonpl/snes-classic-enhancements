# SNES Classic Enhancements

Hakchi2 CE modules that extend the SNES Classic's stock menu and emulators.

## Compatibility

Both modules support the North American, European and Japanese SNES Classic firmware families as of version 1.1.

| Console | Supported firmware versions | Untested versions |
| --- | --- | --- |
| SNES Classic (North America) | 2.0.7, 2.0.13, 2.0.14 | |
| SNES Classic Mini (Europe) | 2.0.7, 2.0.14 | 2.0.13 |
| Super Famicom Mini (Japan) | 2.0.12 | 2.0.14 |

European firmware 2.0.13 and Japanese firmware 2.0.14 have not been tested, but will likely work.

## NES Integration

The traditional way to run NES games on the SNES Classic is to install the NES Classic firmware and run it ("dual-boot" setup). Since it takes some time for the console to reboot, it can become tedious when switching from playing SNES games to NES and vice-versa.

This module allows running NES games on the SNES Classic directly from its original menu using Nintendo's own NES Classic emulator, Kachikachi. Save states and display settings are fully integrated with the SNES Classic UI. No RetroArch or rebooting into the NES firmware is required.

| Mixed Library | Suspend Points Integration |
|:---:|:---:|
| ![](screenshots/mixed-library.png) | ![](screenshots/save-state.png) |
| **NES Rewind** | **NES Decorative Frames** |
| ![](screenshots/nes-rewind.png) | ![](screenshots/frame.png) |

### Features

- Launch NES games directly from the SNES menu.
- Use the same four suspend-point slots, thumbnails and cumulative playtime as SNES games.
- Integrated rewind functionality, with automatic recording of the last 40–50 seconds of gameplay. NES Classic controller supported.
- Preserve cartridge saves.
- Return to the menu using the physical RESET button or Hakchi's controller shortcut.
- Share the SNES display settings: 4:3, Pixel Perfect and CRT Filter.
- Support for all built-in SNES decorative frames around NES games, including dynamic color effects.
- Support for custom frames, color masks and per-game frame selection.
- Optional button remapping and Quick Save/Load through the Button Mapping & Quick Save module.
- No modification of Nintendo's executables or the read-only firmware.

### Building the hmod

1. Download or clone this repository.
2. Supply your own supported NES Classic or Famicom Classic firmware image
   (`.hsqs` file, see list below).
3. Run the packaging script for your operating system.

#### Windows

Open a command prompt. From the repository directory:
```bat
.\tools\nes-integration\build-hmod.cmd path\to\firmware.hsqs
```

#### Linux / WSL

Install squashfs-tools needed to extract the firmware image:
```sh
sudo apt install squashfs-tools
```

From the repository directory:
```sh
./tools/nes-integration/build-hmod.sh path/to/firmware.hsqs
```

### Installing the module

The build script above should have produced `hmods/nes-integration.hmod`

Remove any previous manually installed Kachikachi files or competing modules first. Then import the generated hmod into Hakchi2 CE and install it like any other module.

Add NES games to Hakchi and use the default NES emulator command line supplied by Hakchi (`/bin/clover-kachikachi-wr ...`). Sync your games normally.

### Supported NES firmware images (Kachikachi)

The following firmware images are used as sources for the Kachikachi emulator and its associated resources. They are independent of the SNES firmware running on the console. The builder validates the supplied firmware against the MD5
checksums below.

| Firmware | Usual file name | MD5 |
| --- | --- | --- |
| NES 1.0.2 | dp-nes-release-v1.0.2-0-g99e37e1.hsqs | `e6d0c749051efe354e6ea9731069f1b4` |
| NES 1.0.3 | dp-nes-release-v1.0.3-0-gc4c703b.hsqs | `97646aca217ec598e3a7d2955c00eb6b` |
| NES 1.0.7 | dp-nes-release-v1.0.7-0-g4ea4041.hsqs | `3c051f017ea2d3d5324936f23f7ae49b` |
| Famicom 1.0.5 | dp-hvc-release-v1.0.5-0-g2f04d11.hsqs | `7622cf2e47b567732030d137a1761c65` |

The firmware from the Famicom Mini Weekly Shonen Jump
50th Anniversary Edition (3.0.1) has not been tested and
is not currently supported by the builder.

### Rewind

Gameplay is recorded automatically and rewind data is stored alongside suspend points. Press X or hold A on a saved suspend point to enter rewind mode.

Rewind controls:
- L/R or Left/Right: Navigate between checkpoints.
- A: Play/pause.
- Up: Advance one frame.
- START: Resume gameplay at the current position.
- B: Return to the menu.

When using an NES controller, press A to save a floating suspend point to an empty slot, or hold A to overwrite an existing one.

### Decorative Frames

All built-in SNES Classic decorative frames are supported for NES games, including dynamic frames that react to the colors of the game.

Custom frames installed through the Custom Backgrounds hmod are also supported, including dynamic color effects and masks.

#### Per-game frames

A custom frame can be assigned to an individual game by appending the following argument to its command line in Hakchi:

```sh
--use-decorative-frame /var/lib/clover/backgrounds/12_custom/12_custom_4_3
```

Specify the frame path without the `.png` extension. Select the appropriate frame variant for your display mode.

The following optional arguments enable dynamic color effects:

| Argument | Effect |
| --- | --- |
| `--decorative-frame-hue` | Dynamic hue |
| `--decorative-frame-saturation` | Dynamic saturation |
| `--decorative-frame-luminosity` | Dynamic luminosity |

These effects can also be defined in the frame's `_options.txt` file. An optional `_mask.png` file controls which parts of the frame are affected.

A frame selected through the Display menu takes precedence over the per-game frame. Select No Frame in the Display menu to use individual game frames.

### Distribution

The repository contains integration source, build tooling, the compiled original helpers and checksum lists. It does not contain Nintendo's emulator, launcher, BIOS, graphics, ROMs or firmware. The generated NES integration hmod contains the user's extracted firmware components and should not be redistributed.

## Button Mapping & Quick Save

Adds a controller configuration menu to the SNES Classic's original UI, providing customizable button mappings and in-game save/load shortcuts for the stock emulators.

### Features

- Independent button mappings for both players.
- Customizable Quick Save and Quick Load shortcuts using one to three buttons.
- Independent mappings and shortcuts for NES and SNES games when Native NES Integration is installed.
- Controller test displaying the physical button states of both controllers.
- Menu navigation and rewind controls remain independent of in-game button mappings.

| Controller Config | Quick Save |
|:---:|:---:|
| ![](screenshots/controller-config.png) | ![](screenshots/quick-save.png) |
| **Button Mapping** | **Controller Test** |
| ![](screenshots/button-mapping.png) | ![](screenshots/controller-test.png) |

### Quick Save/Load

Quick Save and Quick Load operate on the last selected suspend-point slot for the current game.

To change the active slot, save or load a different suspend point through the stock menu as usual. Quick Save respects locked suspend points and will not overwrite them.

Quick Save preserves thumbnails, playtime and rewind data.

### Installation

Download `controller-enhancements.hmod` from the Releases page and install it through Hakchi2 CE. Reboot the console after installation or uninstallation.

Installing both this module and Native NES Integration enables the additional NES button mappings and shortcuts.

## Developer information

### Implementation

Hakchi's existing `clover-kachikachi-wr` launches our `/bin/clover-kachikachi` wrapper. It translates Canoe-specific launch arguments and executes the imported Nintendo launcher (`/bin/clover-kachikachi.orig`) through the signal-unblocking helper.

- **Suspend points:** Canoe uses `rollback/0.break`. The wrapper stores a   Kachikachi save-state file at that path, providing the native   `--save-on-quit` and `--load-state-file` flags. Screenshot and SRAM arguments are forwarded unchanged.
- **Audio:** Consume Clover's inherited `--wait-transition-fd` notification before launching Kachikachi, with a bounded wait and fallback delay.
- **RESET:** Unblock SIGINT, SIGQUIT and SIGTERM before exec, preserving the child's process identity. SNES Clover leaves these signals blocked in the child, whereas Kachikachi expects them to be unblocked.
- **Playtime:** A small LD_PRELOAD library loads prior playtime from `state.time`, measures elapsed monotonic seconds, and writes the new total when the emulator exits normally.
- **Display:** Convert `--video-mode` to Kachikachi's native `--graphic-filter` values: `crt720`, `gpu720` and `ppu`. Native NES launch arguments without `--video-mode` are preserved.
- **Rewind:** Kachikachi's native input recording, playback and checkpoint functionality is used to maintain a rolling history of gameplay. Rewind data is stored alongside the native suspend point. A custom replay interface provides checkpoint navigation, playback controls and the ability to resume gameplay at a previous point.
- **Controller navigation:** A Lua extension adds context-sensitive A-button actions to the suspend-point menu, allowing NES Classic controllers to save and rewind without X or Y buttons.
- **Decorative frames:** An OpenGL ES rendering extension draws the selected frame around Kachikachi's game viewport, adapting its dimensions to the NES image. Dynamic color effects are derived from the game image and applied using the frame's color mask and options.

The launch log is `/tmp/kachikachi-launch.log` (overwritten on each launch, lost on reboot).

### Rebuilding the helpers from source

The Mini runs 32-bit ARM hard-float Linux with glibc 2.23. On Ubuntu/WSL, install the cross-compiler, ARM glibc development files and ELF inspection tools:

```sh
sudo apt install gcc-arm-linux-gnueabihf libc6-dev-armhf-cross binutils
```

From the repository directory:

```sh
./tools/nes-integration/build-helpers.sh
```

The script builds and verifies both helpers. It outputs:

- `hmods/nes-integration/bin/unblock-signals`
- `hmods/nes-integration/usr/lib/kachi-playtime.so`

The signal helper is statically linked. The playtime library uses C99 and 32-bit time to avoid newer glibc symbol versions, and the build checks its required symbols against glibc 2.23 using readelf.

Use the normal packaging script afterwards to build the hmod from a supported firmware image.

### Building the controller enhancements module

From the repository directory:
```sh
./tools/controllers/build-helpers.sh
./tools/controllers/build-hmod.sh
```
The resulting package is `hmods/controller-enhancements.hmod`.

## Testing

Special thanks to **AxelStone** for testing on European
hardware and helping diagnose compatibility issues with
third-party HMODs.