# Licensing notes

## Game code

The files in `src\` that come from id Software's DOOM source (linuxdoom 1.10: `am_map.c`, `d_items.c`,
`g_game.c`, `info.c`, `m_menu.c`, the `p_*.c` files, `st_stuff.c`, `wi_stuff.c` and others) are
Copyright (C) 1993-1996 id Software, Inc. They still carry the header of the original 1997 release,
which refers to the "DOOM Source Code License". In 1999 id Software re-released the same DOOM source
code under the GNU General Public License, and this project uses and distributes it under the GNU GPL
version 2 (see `LICENSE`). All PlayStation changes and the new files (`r_ps1.c`, `i_gpu.c`,
`v_video.c`, `w_wad.c`, `i_cd.c`, `i_sound.c`, `i_music.c`, `m_card.c`, `i_video.c`, `d_main.c`,
`psxdata.h`, ...) and the tools in `tools\` are distributed under the same license.

## Game data

No DOOM II data is included: the textures, sprites, sounds, music and levels are converted from the
user's own `DOOM2.WAD`. Do not distribute disc images built from it.

## Third-party parts

- `soundfont\GeneralUser-GS.sf2`: GeneralUser GS v2.0.3 by S. Christian Collins; license in
  `soundfont\LICENSE.txt` (free use, including in software, and redistribution).
- PsyQ SDK (Sony Computer Entertainment): not included. The game is compiled with it, and the prebuilt
  `prebuilt\DOOM.EXE` is statically linked with its runtime libraries (libgpu, libgte, libspu, libetc,
  libapi, libc, libcd, libcard, libpad, libmcrd and others), as is usual for PlayStation homebrew.
- Sony's license data for the disc system area (`LICENSEA.DAT`, `LICENSEE.DAT`): not included; see
  `cd_license\README.txt`.

## Trademarks

DOOM is a trademark of id Software LLC, a ZeniMax Media company. PlayStation is a trademark of Sony
Interactive Entertainment Inc. This project is not affiliated with or endorsed by either company.
