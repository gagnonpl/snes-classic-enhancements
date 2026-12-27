---
Name: Native NES Integration
Category: SNES Classic
Version: 1.1
Creator: Luke Gagnon
Project page: <https://github.com/gagnonpl/snes-classic-enhancements>
---

Launch NES games directly from the SNES Classic's original menu using Nintendo's own NES Classic emulator, Kachikachi. No RetroArch or switching to the NES Classic firmware is required.

## Features

- Launch NES games directly from the SNES menu.
- Use the same four suspend-point slots, thumbnails and cumulative playtime as SNES games.
- Integrated rewind functionality, with automatic recording of the last 40–50 seconds of gameplay. NES Classic controller supported.
- Preserve cartridge saves.
- Return to the menu using the physical RESET button or Hakchi's controller shortcut.
- Share the SNES display settings
- Optional button remapping and Quick Save/Load through the Button Mapping & Quick Save module.

## Compatibility

Supports the following consoles and firmware versions:

- SNES Classic (North America): 2.0.7, 2.0.13, 2.0.14
- SNES Classic Mini (Europe): 2.0.7, 2.0.14
- Super Famicom Mini (Japan): 2.0.12

European firmware 2.0.13 and Japanese firmware 2.0.14 have not been tested, but will likely work.

## Usage

Remove any previous manually installed Kachikachi files or competing modules first before installing this module.

Then add NES games to Hakchi and use the default NES emulator command line supplied by Hakchi (`/bin/clover-kachikachi-wr ...`).  Sync your games normally.

## Rewind

Gameplay is recorded automatically and rewind data is stored alongside suspend points. Press X or hold A on a saved suspend point to enter rewind mode.

Rewind controls:
- L/R or Left/Right: Navigate between checkpoints.
- A: Play/pause.
- Up: Advance one frame.
- START: Resume gameplay at the current position.
- B: Return to the menu.

When using an NES controller, press A to save a floating suspend point to an empty slot, or hold A to overwrite an existing one.

## Limitations

Gameplay demos and decorative SNES borders/frames are not supported for NES games.

![](https://raw.githubusercontent.com/gagnonpl/snes-classic-enhancements/master/screenshots/save-state.png)
![](https://raw.githubusercontent.com/gagnonpl/snes-classic-enhancements/master/screenshots/nes-rewind.png)