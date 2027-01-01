# Podrace for Wii

This fork of [Nintendont](https://github.com/FIX94/Nintendont) starts the original USA LEGO Star Wars disc
(`GL5E4F`, revision 0) in Wii mode and records the run for [Podrace](https://github.com/ellierocks/podrace), in the
format its `podrace.dol` writes on a GameCube. The branch `podrace` holds it; `master` follows Nintendont.

It is experimental: it has recorded a few short runs, on one Wii. The first one's loads were 3 to 8% slower than
`podrace.dol`'s on the same Wii. What was changed for that (see [Loads](#loads)) is still to be measured with the
[load test](#the-load-test).

## What is different from Nintendont

- **Its own menu** (see [The menu](#the-menu)) in place of Nintendont's, and none of Nintendont's settings. It
  starts the disc in the drive, with the memory card in slot A, the console's own controller ports and no video
  changes. It refuses any other disc, and it refuses to start without an SD card to record on.
- **A recorder inside the game** ([resident.c](resident.c)), the one from `podrace.dol`. The loader copies it into
  memory the game can't see. The kernel sends the game's start through it, and it hooks the game's controller read.
- **The kernel writes the recording** ([kernel/Podrace.c](../kernel/Podrace.c)). The recorder fills 512-byte blocks in
  shared memory ([shared.h](shared.h)), and the kernel adds each to the file. It leaves the SD card alone while the
  game loads. A write that fails gets up to ten tries in half a second. If none works, the recording ends with the
  blocks that are saved, and the bar at the top left turns red.
- **The loader makes the file** ([loader/source/podrace.c](../loader/source/podrace.c)):
  `podrace/replays/YYYY-MM/YYYYMMDD_HHMMSS_NNNNNN.podrace`, with the run's header and the game's saves from the memory
  card. The file grows a block at a time, about 25 KiB a minute.
- **Loads are meant to take as long as from a GameCube** (see [Loads](#loads)).

Times in a recording are in the GameCube's ticks, so Podrace's tools read it as they read any other. The header's
`WII_MODE` flag says where it came from, and `recorder` has the version of the app. Versions 1 to 5 all wrote 1 there.

## The menu

The app opens on a menu. Start begins the game with what the menu shows; the choices are kept in `podrace/wii.ini` on
the SD card.

- **Codes.** Podrace's own Gecko codes ([codes.ini](codes.ini), a copy of `Launcher/podrace/assets/codes.ini`), each
  off until it is turned on. A `podrace/codes.ini` on the SD card replaces the list. The loader writes the codes that
  are on to `podrace/wii.gct` for Nintendont's code handler, which runs them after each controller read and thread
  wake, not once a frame as Dolphin does. The recording has them too: its header's `code_sectors` and `code_bytes`,
  and after the saves a `codes.ini` with only those codes, as Podrace writes one for a run.
- **Log for troubleshooting.** Off until it is turned on. `ndebug.log` at the root of the SD card. Nintendont writes
  some hundreds of lines each time the game starts or resets, which takes a few seconds.
- **Load test.** Off unless it is turned on, each time. See [below](#the-load-test).

## The load test

The game plays itself through the 17 level loads of the record route, with nobody at the controller, and records it. That
shows what each load takes under each setting, instead of one played recording at a time.

- **What it plays** is [load-test.h](load-test.h): the route in four parts, each from a start of the game, with the game's
  Music option held off. It is the script Podrace times its own loads with (`Tools/podrace/load-times.py podrace`), which reaches the
  Diner with a few presses and then asks the game for one level after another. Each step also waits for the game's loader,
  as a real drive takes its own time. A part that gets stuck for two minutes is given up for the next one.
- **A pass** is the four parts, about 15 minutes. The menu has one pass, or ten, which take about 2 hours 40.
- **Each pass holds reads back by its own shares** (see [Loads](#loads)), which are `test_shares` in
  [loader/source/podrace.c](../loader/source/podrace.c). The usual ones come first, in the middle and last, so that a
  drive getting warm shows. The header keeps them all, and the log says them at each start of the game.
- **The recording is marked** with `LOAD_TEST` in the header, so that it is never taken for a run.
- **It has a blank memory card of its own**, `podrace/loadtest.raw` on the SD card, made anew each time and played with
  Nintendont's memory card emulation. The card in slot A is neither read nor written. No codes are on, and the log is.
- **The console turns itself off** once the recording is on the SD card, or when it can't be written. Holding L+R+Z+Down
  ends it early.

To change the script, change it in Podrace too (`Tools/podrace/dol/load-test.h`), where `test-loads.py` plays it in the
emulator and checks that every level loads.

## Loads

A load is the drive's time and, between reads, the game's own. Two things differ from a GameCube, in opposite
directions:

- **The processor is half as fast again**, so the game asks for its next piece of the disc sooner.
- **Nintendont's kernel stands between the game and the drive.** It sees a read a little after the game asks, and
  tells the game a little after the drive is done.

Nintendont's own way costs far more than the processor wins. Its main loop hands each read to a thread, the two wait
on each other with a timer that takes several times what it is asked for, and the data is read into the kernel's
memory and copied to the game's. The first recording's log put that at 0.69 ms a read, and its loads came out 3 to 8%
slower than `podrace.dol`'s on the same Wii. The first builds could still be set to read that way, which their
recordings say with `SLOW_READS` in the header.

So once the game has started, the main loop runs a read itself ([RealDI_DirectStart](../kernel/RealDI.c)): it tells
the drive to write straight into the game's memory, as a GameCube's drive does, and while reads follow one another it
goes round without its waits. The start of the game, the lowest memory and anything the drive can't write to directly
still go Nintendont's way.

What is left is corrected at the one place that sets the pace, the moment the drive gets a read. Each read is held
back by half the time the game took since the last one ended, less what the kernel has cost since the drive finished
that one. Where the kernel cost more than that, the load is late, and later reads are held less until it has caught
up. A hold of half a millisecond or more is not waited out on the spot: the main loop keeps the read and goes on
turning until it is due.

Reads over 100 ms apart are not one load's and are not held, unless the game's loader was busy all through the
pause. Then the pause is the game working on what it has read, up to a pause of 1.5 seconds, and the next read is
held for half of its first 100 ms and a tenth of the rest. That share is measured, not reasoned: the Diner's longest
piece has two such pauses that come to 593 ms. With none of them held it took 162 frames, with half of them held 180
to 183, and `podrace.dol` on the same Wii takes 169 to 174. A likely reason, not a shown one: work that
long is mostly moving data through memory, which the faster processor speeds up less than it does short work.

What no hold can reach is the game's work before a piece's first read and after its last, and work it does while
the drive is reading. The log says how much of the first two there is.

After each load the log has a line like

    Podrace: load of 517 reads, 517 direct: 2100 ms in the drive, 70 between, 12 held, 3 late, 0 owed, a read 6 us to start and 30 to end, a turn 18 us

with the time reads were held, the time they went late and how much of that was never made up, the kernel's cost
before and after the drive, and how long the main loop takes to go round. Then one for each stretch the game's
loader was busy in, which is a piece in Podrace's load check:

    Podrace: busy 2870 ms, 4 before its 1025 reads and 12 after: 2300 ms in the drive, 520 between, 250 held, pauses 610 300 90 20 3 2, the long ones 340 ms and the longest 210

The six counts are the pauses between reads under 50 us, 200 us, 1 ms, 10 ms and 100 ms, and the longer ones. The
kernel sees the loader start and stop up to a frame late. The test is `load-times.py verify` in
Podrace, which compares a recording with ones `podrace.dol` made on the same Wii.

## Building

    podrace/build.sh

It needs podman or docker. The result is `podrace/out/apps/podrace`, to copy into `apps` on an SD card. Nintendont only
builds with the compilers of 2019, so [Containerfile](Containerfile) takes those from an archive and checks their
hashes.

`podrace/test/recording.py` then runs the recorder and the kernel's part of it, as they were just built, in QEMU
with an SD card whose writes fail. It needs QEMU's user mode (`qemu-user`), `dosfstools` and `mtools`.

A version for players is a tag `wii-N`, with N as the `<version>` in [app/meta.xml](app/meta.xml), one more than
the last. Its build is published as `podrace-wii.zip`, which Podrace's packages take
(`Tools/podrace/fetch-wii-app.sh` there names the tag and the zip's hash). Podrace tells a card's app from its own by
that number, so every published build needs a new one.

With the log on, lines that start `Podrace:` say whether the recorder got into the game, what stopped a recording
and what each load took.
