Sony license data for the CD images (not included)

A PlayStation disc starts with Sony's license sectors, which real consoles check before they boot
the game. Copy these two files from a PsyQ SDK (folder cdgen\LCNSFILE) into this folder:

  LICENSEA.DAT  - America (used for doom2psx.bin)
  LICENSEE.DAT  - Europe  (used for doom2psx_eu.bin)

Without them make_disc still writes the images, with an empty system area. Emulators that skip the
BIOS intro start them; real consoles may not.
