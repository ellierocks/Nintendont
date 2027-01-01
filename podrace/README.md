# Podrace for Wii

This fork of [Nintendont](https://github.com/FIX94/Nintendont) starts the original USA LEGO Star Wars disc
(`GL5E4F`, revision 0) in Wii mode and records the run for [Podrace](https://github.com/ellierocks/podrace), in the
format its `podrace.dol` writes on a GameCube. The branch `podrace` holds it; `master` follows Nintendont.

It is experimental. Nothing here has run on a Wii or been compared with a GameCube yet.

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

- **Loads are meant to take as long as from a GameCube** (see [Loads](#loads)).

Times in a recording are in the GameCube's ticks, so Podrace's tools read it as they read any other. The header's
`WII_MODE` flag says where it came from.

## Loads

A load is the drive's time and, between reads, the game's own. Two things differ from a GameCube, in opposite
directions:

- **The processor is half as fast again**, so the game asks for its next piece of the disc sooner.
- **Nintendont's kernel stands between the game and the drive.** It sees a read a little after the game asks, and
  tells the game a little after the drive is done.

The kernel corrects both at the one place that sets the pace, the moment the drive gets a read. It holds each read
back by half the time the game took since the last one ended, less what the kernel has cost since the drive finished
that one. The drive then gets its reads when a GameCube would send them, and reads ahead as it would there. Reads over
100 ms apart are not one load's and are never held. Two of Nintendont's waits of 0.2 ms are 0.02 ms here, so that the
cost is small enough to take off.

Where the game's time between two reads is under twice the kernel's cost, the read can only go late. That matters
only while the drive has the data ready; while the game waits for the drive, it is the drive that sets the time.

Nothing says yet how close this comes. After each load the log has a line like

    Podrace: load of 517 reads: 2100 ms in the drive, 70 ms between, 12 ms held, 90 ms late, 260 us a read, last 150 and 110

with the time reads were held, the time they went late, and the kernel's cost for a read (the last one's before and
after the drive). The test is `load-times.py compare` in Podrace, with recordings that `podrace.dol` made on the same
Wii as the reference.

## Building

    podrace/build.sh

It needs podman or docker. The result is `podrace/out/apps/podrace`, to copy into `apps` on an SD card. Nintendont only
builds with the compilers of 2019, so [Containerfile](Containerfile) takes those from an archive and checks their
hashes.

With logging on, as it is for now, the kernel writes `ndebug.log` at the root of the SD card. Lines that start
`Podrace:` say whether the recorder got into the game, what stopped a recording and what each load took.
