# Super Mario War DS+

A full port of **Super Mario War 2.0** (beta 1.1) to the original **Nintendo DS** (4 MB of RAM).
Play complete local matches against up to 3 CPU players, with almost every mode, map, item and
menu of the PC game, music and sound effects.

> Not affiliated with the older `Super-Mario-War` DS port by DS-Homebrew: this is a new port,
> written from the Super Mario War 2.0 code base.

## Features

- 1 human player + up to 3 CPU players, teams
- All 22 game modes (Classic, Frag, Time Limit, Jail, Coins, Stomp, Eggs, Capture the Flag,
  Chicken, Tag, Star, Domination, King of the Hill, Race, Owned, Frenzy, Survival, Greed,
  Health, Card Collection, Chase, Shyguy Tag)
- Single game, Tournament, Tour and **World** match types, minigames, bonus wheel
- All the maps and worlds of the 2.0 release, map browser with thumbnails, map filters
- Music (streamed) and sound effects
- Options and controls saved on the SD card (`fat:/data/smwds/`)
- The whole 640x480 screen scaled to the 256x192 top screen, with the DS 2D hardware doing
  part of the work (hardware background layers, double buffering)
- 60 frames per second game logic; when a frame is too heavy only its drawing is skipped,
  the game never slows down
- Sleep mode when the lid is closed, *Exit* back to the loader / flashcart menu
- The bottom screen stays dark; touch it to show (or hide again) the status log

## Installation

1. Copy `smwds+.nds` anywhere on the SD card of your flashcart (R4, etc.).
2. Start it from the flashcart menu.

The game data is inside the `.nds` file (NitroFS). If the loader doesn't tell the game where
the file is, the game looks for itself on the SD card (up to 3 folders deep).

Emulators: works on melonDS (direct boot).

## Controls

| In game | |
|---|---|
| D-Pad | move (Down: duck / go through some platforms) |
| B | jump |
| Y | run |
| X | use the stored item |
| START | pause |
| SELECT | exit the match |

| In menus | |
|---|---|
| D-Pad | move |
| A | select |
| B | back |
| Y | random choice |
| R | fast scroll |

Controls can be changed in *Controls*.

## Not included

- Network multiplayer and local multiplayer with more than one human player
- Level and world editors
- Converted graphics are scaled down to the DS screen; music is re-encoded (IMA-ADPCM)

## Building

Requirements:

- [devkitPro](https://devkitpro.org) with devkitARM, libnds (calico), maxmod and libfat
  (`dkp-pacman -S nds-dev`)
- The converted game data in a `nitrofiles/` folder. The easiest way to get it is to extract
  it from the release ROM with `ndstool` (included in devkitPro)

Steps:

```bash
# 1. get the game data from the release ROM
/opt/devkitpro/tools/bin/ndstool -x smwds+.nds -d nitrofiles

# 2. build
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
make
```

The result is `smwds+.nds`.

### Source layout

- `source/` – the Super Mario War 2.0 code with the DS changes (`#ifdef __NDS__`)
- `ds/` – the DS layer: SDL 1.2 replacement (video, input, timers), rendering on the DS
  hardware, sound (maxmod), memory management (compacting pixel heap), NitroFS / SD card
- `tools/host/` – a PC build of the DS layer used for automated tests (scripted input,
  screenshots, memory and performance measurements)

## Credits

- **Super Mario War**: Florian Hufsky, Two52 and the Super Mario War team and community
  (see the original `CREDITS`), based on *Mario War* by Samuele Poletto
- **Super Mario War 2.0**: Mátyás Mustoha (mmatyas) and contributors
  (<https://github.com/mmatyas/supermariowar>)
- **DS port (Super Mario War DS+)**: this project
- Fonts: public domain X11 "misc-fixed" bitmap fonts
- Built with devkitPro, libnds/calico and maxmod

Super Mario War is a non-commercial fan game. Mario and related characters are trademarks of
Nintendo; this project is not affiliated with or endorsed by Nintendo.

## License

GNU General Public License, version 2 (the license of Super Mario War). See `LICENSE`.
