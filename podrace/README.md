# Podrace for Wii

This fork of [Nintendont](https://github.com/FIX94/Nintendont) starts the original USA LEGO Star Wars disc
(`GL5E4F`, revision 0) in Wii mode and records the run for [Podrace](https://github.com/ellierocks/podrace), in the
format its `podrace.dol` writes on a GameCube. The branch `podrace` holds it; `master` follows Nintendont.

It is experimental. Nothing here has been compared with a GameCube yet, and a Wii in Wii mode runs the game's code
half again as fast, so loads and busy scenes can come out shorter than on the disc's own console.

## What is different from Nintendont

- **No menu and no settings.** It starts the disc in the drive, with the memory card in slot A, the console's own
  controller ports and no cheats or video changes. It refuses any other disc, and it refuses to start without an SD
  card to record on.
- **A recorder inside the game** ([resident.c](resident.c)), the one from `podrace.dol`. The loader copies it into
  memory the game can't see. The kernel sends the game's start through it, and it hooks the game's controller read.
- **The kernel writes the recording** ([kernel/Podrace.c](../kernel/Podrace.c)). The recorder fills 512-byte blocks in
  shared memory ([shared.h](shared.h)), and the kernel adds each to the file. It leaves the SD card alone while the
  game loads.
- **The loader makes the file** ([loader/source/podrace.c](../loader/source/podrace.c)):
  `podrace/replays/YYYY-MM/YYYYMMDD_HHMMSS_NNNNNN.podrace`, with the run's header and the game's saves from the memory
  card. The file grows a block at a time, about 25 KiB a minute.

Times in a recording are in the GameCube's ticks, so Podrace's tools read it as they read any other. The header's
`WII_MODE` flag says where it came from.

## Building

    podrace/build.sh

It needs podman or docker. The result is `podrace/out/apps/podrace`, to copy into `apps` on an SD card. Nintendont only
builds with the compilers of 2019, so [Containerfile](Containerfile) takes those from an archive and checks their
hashes.

With logging on, as it is for now, the kernel writes `ndebug.log` at the root of the SD card. Lines that start
`Podrace:` say whether the recorder got into the game and what stopped a recording.
