# DOOM II for PlayStation 1

A port of the complete DOOM II to the original PlayStation: all 32 levels, the demos, menus,
intermissions, finale texts and the cast, General MIDI music and memory card saves. The game logic is
id Software's DOOM source (linuxdoom 1.10); the renderer, sound, music, data loading and input are new
code written for the PlayStation with the PsyQ SDK. All game data is converted from **your own
DOOM2.WAD** - nothing from the game is included here.

**Status: beta.** Tested in DuckStation (automated runs through every level, the demos, saving and
loading, intermissions and the ending) and on a PlayStation 2, but **not yet on a real PlayStation** -
reports from real consoles and ODEs are very welcome.

![Screenshots](docs/screenshots.png)

## Make your disc (no SDK needed)

You need Python 3.8 or newer with numpy, scipy and Pillow, and the DOOM II v1.9 IWAD
(`DOOM2.WAD`, 14,604,584 bytes, MD5 `25e1459ca71d321525f84628f45ca8cd`).

```
pip install numpy scipy pillow
make_disc.bat "C:\path\to\DOOM2.WAD"
```

On other systems: `python tools/make_disc.py --wad /path/to/DOOM2.WAD`. The first run takes a few
minutes (slow steps are cached in `out\cache`) and writes:

- `out\doom2psx.cue` / `.bin` - with the US license data
- `out\doom2psx_eu.cue` / `.bin` - with the European license data

It is the same program on both: the console's BIOS selects 50 or 60 Hz, and the game runs at Doom's
35 tics per second either way. The disc holds two files: `DOOM.EXE` (420 KB, ready-made in
`prebuilt\`) and `DOOM2.DAT` (about 42 MB, all levels).

**Sony license data.** A PlayStation disc starts with Sony's license sectors (they also hold the logo
shown at boot). They are not included: copy `LICENSEA.DAT` and `LICENSEE.DAT` from a PsyQ SDK
(`cdgen\LCNSFILE`) into `cd_license\` before running make_disc. Without them the images get an empty
system area; DuckStation boots those with a real BIOS (also with the BIOS intro), real consoles are
untested.

## Running

- **Emulators:** DuckStation is recommended. Run at 100 % speed, memory card in slot 1.
- **Real PlayStation:** an ODE (xStation, PSIO, ...) or a CD-R on a console that boots them. Untested
  so far - please report how it goes, with the console model.
- **PlayStation 2 (POPS / POPStarter):** convert the CUE/BIN to VCD (for example with cue2pops). The
  game reads the pad through the BIOS driver and never sends DualShock configuration commands (libpad
  does, and that hangs POPS), so it does not switch the DualShock to analog by itself: press the
  ANALOG button. The `$D2LS` / `$D2LS_ALT` POPS cheats are not needed. If menu pictures or monsters
  are missing on POPS, try texture upload mode 1 (Select + Triangle x4, see Cheats). Older builds had
  a sprite cache bug with the same symptoms, so mode 0 (the default) should now work on POPS too -
  reports welcome.

## Easy on old CD drives

The data is split into packs: a common pack (status bar, menus, weapons, common sounds - read once
at start-up), one pack per level and packs for the screens (title, intermission, finale, cast, demos).
A level pack is one sequential read of about 1-1.5 MB when the level starts: geometry and sprites go
to RAM, textures to VRAM, sounds and the song's instruments to the SPU. **After that the CD drive motor
stops, and there is no disc access at all during play**: the music is not streamed (no CD-DA or XA),
the SPU synthesizes it from samples. The disc is read again only between levels, for the
intermission and finale screens and when a game is loaded.

## Controls (PlayStation pad, DualShock)

The sticks work when the DualShock is in analog mode (press **ANALOG**, the red light comes on; it can
be switched at any time). A digital pad works too, with the D-pad.

| Button | In the game | In the menus |
|---|---|---|
| Left stick | move and strafe (smooth, full tilt = run) | choose |
| Right stick left/right | turn (smooth, slower near the centre for aiming; speed: Options - Mouse Sensitivity) | |
| D-pad up/down | forward / back | choose |
| D-pad left/right | turn | volume sliders |
| L1 / R1 | strafe left / right | |
| Square or R2 | fire | select |
| Cross | use (doors, switches) | select; "yes" in questions |
| Circle | run (hold) | back; "no" in questions |
| Triangle / L2 | next / previous weapon | back; "no" |
| Start | menu | close the menu |
| Select | automap | close the menu |
| L2 / R2 on the automap | zoom out / in | |

Menu: New Game (skill), Options (End Game, messages on/off, Mouse Sensitivity - right stick turning
speed, sound and music volume), Load Game, Save Game.

### Cheats

During play, **hold Select** and press a sequence (while Select is held the buttons do not fire or
move; a short press of Select alone opens the automap as usual):

| Select + | Effect |
|---|---|
| Up Up Up Up | god mode on/off (iddqd) |
| Right Right Right Right | all weapons, full ammo, all keys, 200 armour (idkfa) |
| Down Down Down Down | no clipping on/off (idclip) |
| Left Left Left Left | full map; again: with things; again: off (iddt) |
| R1 / L1 = +/-1, R2 / L2 = +/-10 levels, then Cross | warp to a level (idclev), the number is shown as a message |
| Triangle x4 | texture upload mode 0 / 1 (1 is a fallback for POPS) |

As in the original, after a warp the player starts with the pistol and the codes have to be entered
again. The messages are visible when Messages is on in Options.

## Saves

Memory card in slot 1, six slots. Every slot is a file of its own with an icon (the status bar face)
and a name like "DOOM II MAP05 THE WASTE TUNNELS", visible in the BIOS memory card manager. A save is
Doom's standard savegame compressed with LZSS, usually 1-3 of the card's 15 blocks. An unformatted
card can be formatted from the game.

## What it does

- Game logic: id's code (monsters, weapons, doors, lifts, secrets, version 1.9 demos - the demos in
  DOOM2.WAD play back in sync).
- Renderer on the GPU: the BSP is walked front to back and drawn in order through the ordering table;
  walls with Doom's texture alignment; floors and ceilings as the subsector polygons, cut into cells on
  the GTE; the sky in screen space (with Doom's sky hack); Doom's lighting (sector light, distance
  fading, wall contrast, muzzle flashes, light amplification goggles, invisibility); sprites with 8
  rotations through a sprite cache in VRAM; automap, status bar, messages, damage and bonus flashes.
- 320x240 screen (3D view 320x208 above the status bar), Doom's pictures stretched 6:5 vertically.
- Sound effects in PS-ADPCM on SPU voices 0-7 with stereo and distance attenuation.
- General MIDI music: a MUS sequencer in the VSync interrupt on SPU voices 8-23 plays the songs as GM
  (channel 15 drums, the others GM programs) with instrument samples from the GeneralUser GS
  SoundFont. For every song the converter (`tools\gmmusic.py`) takes only the zones its notes use,
  applies the zone filters, resamples to the needed bandwidth (6-22 kHz), fits loops to ADPCM blocks,
  turns SoundFont envelopes into SPU ADSR, and balances the loudness of all songs with a model of the
  player. Velocity, channel volume and expression curves, pitch bend, sustain and exclusive classes
  (hi-hats) are handled. Up to 100 KB of SPU RAM per song.
- The finale texts after MAP06/11/20/30 and the secret levels, and the cast with BOSSBACK.

## Limitations

- Frame rate: 25-35 fps on most levels, 14-20 fps in the heaviest views (MAP11-13, MAP27). Game time
  does not depend on it (35 tics/s).
- The PlayStation's memory (2 MB RAM, 1 MB VRAM, 512 KB sound RAM) is not enough for everything on the
  fullest levels:
  - simplified monster sprites (fewer colours, 4 instead of 8 rotations for some monsters, some at half
    resolution) on MAP10, 15, 17, 20 and 27-29;
  - sound effects at a lower sample rate: 8 kHz on MAP10/11/14/17/20/25, 6 kHz on MAP23/27-29,
    5.5 kHz on MAP30;
  - a few of the largest wall textures at half resolution on MAP08, 09, 10, 13 (1-4 each) and MAP19, 28
    (8 each), so that two sprite cache pages fit in VRAM.
- In the very busiest views a sprite can disappear for a single frame while the sprite cache repacks.
- No network play (deathmatch/coop), no gamma correction or screen size options.
- Affine texture mapping, as in every PlayStation game (slight warping on close walls).
- Music: one layer per note (no stereo SoundFont layers), no LFO (vibrato/tremolo), no modulation
  envelope or reverb; 16 voices (in the densest passages old notes give way to new ones).

## Building from source

The game program needs the PsyQ SDK (a folder with `bin`, `include`, `lib`; not included) and Python
3 with numpy, scipy and Pillow:

```
build.bat --wad "C:\path\to\DOOM2.WAD"     convert the data and build everything (a few minutes at first)
build.bat                                  the code only, data from build\DOOM2.DAT
build.bat --sdk "C:\path\to\psyq"          another PsyQ folder (default: .\sdk)
```

The old PsyQ tools cannot handle spaces or non-ASCII characters in paths, so `sdk` is linked to the
SDK through a junction. `tools\cpe2exe.py` and `tools\mkcd.py` replace the SDK's DOS tools (which do not
run on 64-bit Windows). A release build also refreshes `prebuilt\DOOM.EXE` and `prebuilt\DOOM.json`
(the memory the converter plans with).

Test builds: `build.bat --test N` builds `build\doomtestN.cue` with a scripted run from
`src\t_test.c` that prints results and takes screenshots: 1 MAP01, 2 tour of all levels, 3 demos,
4 save/load, 5 intermission and finale screens, 6 performance, 8 DualShock sticks, 9 SPU envelopes,
10 menus, 11 cheats, 12 texture upload mode 1, 13 sprite cache and menu on MAP03, 14 a level ending
with the memory full, 15 memory under fire on the fullest levels, 16 the half resolution walls.

## Project layout

- `src\` - the game. id's modules (`p_*`, `g_game.c`, `m_menu.c`, `st_stuff.c`, `wi_stuff.c`,
  `f_finale.c`, `am_map.c`, `hu_stuff.c`, `s_sound.c`, `info.c`, ...) with PlayStation changes, and the
  platform layer: `r_ps1.c` (renderer), `i_gpu.c` (frame buffers, VRAM sprite cache), `v_video.c` (2D),
  `w_wad.c` (packs instead of the WAD), `i_cd.c` (disc), `i_sound.c` (sound effects), `i_music.c`
  (music), `m_card.c` (memory card), `i_video.c` (pad), `d_main.c` (main loop, title, demos).
- `tools\convert.py` - DOOM2.WAD to `DOOM2.DAT`: textures and flats into VRAM (MaxRects, 8/4 bit),
  subsector polygons (`geometry.py`), the sprite codec (`spritecodec.py`), PS-ADPCM (`adpcm.py`), music
  (`gmmusic.py`: SoundFont to per-song instrument banks), VRAM layout (`vram.py`), WAD and `info.c`
  parsing (`doomdata.py`).
- `tools\make_disc.py` - the disc images from your WAD and `prebuilt\DOOM.EXE`; `tools\build.py`,
  `tools\cpe2exe.py`, `tools\mkcd.py` - building the program and the disc images.
- `soundfont\GeneralUser-GS.sf2` - the GeneralUser GS v2.0.3 GM bank by S. Christian Collins, kept in the
  repository as 2 MB parts (`.part01`...) that the converter puts together (checked against `.sha256`).
- `docs\` - screenshots.

## License and credits

- The code is distributed under the GNU General Public License version 2 (`LICENSE`). It is based on
  the DOOM source code by id Software, released under the GPL in 1999 - see `NOTICE.md`.
- DOOM II game data is **not** included; you need your own `DOOM2.WAD`.
- Music instruments: GeneralUser GS v2.0.3 (c) S. Christian Collins, free to use and redistribute
  (`soundfont\LICENSE.txt`, http://www.schristiancollins.com).
- Built with Sony's PsyQ SDK, which is not included. Like most PlayStation homebrew, the prebuilt
  `DOOM.EXE` is linked with the PsyQ runtime libraries.
- DOOM is a trademark of id Software; PlayStation is a trademark of Sony Interactive Entertainment.
  This project is not affiliated with or endorsed by either.
- This port was developed together with an AI coding assistant, which wrote most of the code; the
  author directed the work and playtested it.
