---
Name: Native NES Integration for SNES Classic
Category: SNES Classic
Version: 1.0
Creator: Luke Gagnon
Project page: <https://github.com/gagnonpl/snes-classic-enhancements>
---

# NES games on the SNES Classic

Play compatible NES games directly from the SNES Classic's original menu
using Nintendo's own NES Classic emulator, Kachikachi. No RetroArch or
switching to the NES Classic firmware is required.

## Features

- Launch NES games directly from the SNES menu.
- Use the same four suspend-point slots, thumbnails and cumulative playtime as SNES games.
- Preserve cartridge saves.
- Return to the menu using the physical RESET button or Hakchi's controller shortcut.
- Share the SNES display settings

## Usage

Remove any previous manually installed Kachikachi files or competing modules first before installing this module.

Then add NES games to Hakchi and use the default NES emulator command line supplied by Hakchi (`/bin/clover-kachikachi-wr ...`).  Sync your games normally.

## Limitations

Rewind, gameplay demos and decorative SNES borders/frames are not implemented for NES games, since these are not supported by the NES emulator. Selecting rewind loads the ordinary suspend point instead.

![](https://raw.githubusercontent.com/gagnonpl/snes-classic-enhancements/master/screenshots/save-state.png)