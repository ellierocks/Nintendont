#!/usr/bin/env python3
"""Records on an SD card whose writes fail, which nobody can try on a Wii.

The recorder runs in qemu-ppc (game.c) and the kernel's part of it in qemu-armeb (kernel.c), both as
podrace/build.sh built them for the app. They share memory as the Wii's two processors do. Build first.
Needs QEMU's user mode, mkfs.fat and mtools: qemu-user, dosfstools and mtools in Debian and Ubuntu.

    podrace/build.sh && podrace/test/recording.py
"""
import pathlib
import struct
import subprocess
import tempfile
import unittest
import zlib

HERE = pathlib.Path(__file__).resolve().parent
RECORDER = HERE.parents[1] / "loader/data/podrace_resident.bin"
# From shared.h, from PODRACE_BASE on, and journal.h.
SETUP, STATE = 0x4000, 0x4080
PODR, PRG1, PAD1 = 0x504F4452, 0x50524731, 0x50414431
ERROR_CARD = 11
BLOCKS = 64  # That the recorder can get ahead of the card
LIMIT = 200
RUN = 7
FOLDERS = "/podrace", "/podrace/replays", "/podrace/replays/2027-01"
FILE = FOLDERS[-1] + "/20270101_120000_000007.podrace"
STOP = 0x74  # L+R+Z+Down
# What the middle of the bar is, from resident.c.
NO_BAR, YELLOW, GREEN, RED = 0, 0xD210D292, 0x91369122, 0x515A51F0
# Which writes fail, for kernel.c.
EVERY_OTHER, ALL = 1, 2


class Wii:
    """A Wii that has just started the game, with the recording's file as the loader makes it."""

    def __init__(self, folder):
        self.folder, self.card = folder, folder / "card"
        with open(self.card, "wb") as card:
            card.truncate(64 << 20)
        # With clusters this small, every block also changes the card's table of them.
        subprocess.run(["mkfs.fat", "-F", "32", "-s", "1", self.card], check=True, stdout=subprocess.DEVNULL)
        header = folder / "header"
        header.write_bytes(struct.pack(">2I504x", PRG1, RUN))
        subprocess.run(["mmd", "-i", self.card, *("::" + name for name in FOLDERS)], check=True)
        subprocess.run(["mcopy", "-i", self.card, header, "::" + FILE], check=True)
        memory = bytearray(0x10000)
        recorder = RECORDER.read_bytes()
        memory[:len(recorder)] = recorder
        struct.pack_into(">6I40x64s", memory, SETUP, PODR, RUN, 0, 1, LIMIT, 0, FILE.encode())
        struct.pack_into(">3I", memory, STATE, RUN, 0, LIMIT)
        (folder / "memory").write_bytes(memory)
        with open(folder / "memory", "r+b") as shared, open(self.card, "r+b") as card:
            self.programs = []
            for qemu, program, words in (("qemu-armeb", "kernel.elf", 3), ("qemu-ppc", "game.elf", 1)):
                files = shared.fileno(), card.fileno()
                self.programs.append(subprocess.Popen([qemu, HERE / program], pass_fds=files,
                                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE))
                self.ask(self.programs[-1], bytes(files), words)

    @staticmethod
    def ask(program, request, words):
        program.stdin.write(request)
        program.stdin.flush()
        answer = program.stdout.read(4 * words)
        if len(answer) != 4 * words:
            raise AssertionError(f"{program.args[1].name} ended with {program.wait()}")
        return struct.unpack(f">{words}I", answer)

    def play(self, frames, held=0):
        """Plays this many frames and returns the colour of the bar in the last one."""
        return self.ask(self.programs[1], bytes((frames, held)), 1)[0]

    def save(self, turns=10, fails=0, seconds=0):
        """Has the kernel look for blocks to save this many times. Returns how many blocks are saved, the
        error and how often it tried to write. `fails` says which of its tries fail, each after `seconds`."""
        return self.ask(self.programs[0], bytes((turns, fails, round(seconds * 100))), 3)

    def off(self):
        for program in self.programs:
            program.stdin.close()
            program.wait()
            program.stdout.close()

    def recorded(self):
        """Turns the Wii off and returns how many blocks the file has, how many frames are in them, and
        whether the last one says that the player stopped."""
        self.off()
        subprocess.run(["mcopy", "-n", "-i", self.card, "::" + FILE, self.folder / "file"], check=True)
        file = (self.folder / "file").read_bytes()
        blocks = [file[at:at + 512] for at in range(512, len(file), 512)]
        frames = flags = 0
        for number, block in enumerate(blocks):
            magic, run, seq, first = struct.unpack_from(">4I", block)
            length, _, _, crc = struct.unpack_from(">4I", block, 496)
            assert (magic, run, seq, first) == (PAD1, RUN, number, frames), f"block {number}"
            assert crc == zlib.crc32(block[:508]), f"block {number} is damaged"
            frames += length
            flags = block[47]
        return len(blocks), frames, bool(flags & 1)


class Recording(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.wii = Wii(pathlib.Path(folder.name))
        self.addCleanup(self.wii.off)

    def play(self, seconds, **fails):
        for _ in range(seconds):
            self.assertEqual(self.wii.play(60), NO_BAR)
            saved, error, _ = self.wii.save(**fails)
            self.assertEqual(error, 0)
        return saved

    def test_a_good_card(self):
        self.play(20)
        self.assertEqual(self.wii.play(90, STOP), YELLOW)
        saved, error, _ = self.wii.save()
        self.assertEqual((self.wii.play(1), error), (GREEN, 0))
        self.assertEqual(self.wii.recorded(), (saved, 20 * 60 + 90, True))

    def test_every_write_fails_once(self):
        self.play(20, fails=EVERY_OTHER)
        self.wii.play(90, STOP)
        saved, error, _ = self.wii.save(fails=EVERY_OTHER)
        self.assertEqual((self.wii.play(1), error), (GREEN, 0))
        self.assertEqual(self.wii.recorded(), (saved, 20 * 60 + 90, True))

    def test_the_card_goes_while_playing(self):
        before = self.play(20)
        self.wii.play(250)
        saved, error, tries = self.wii.save(fails=ALL)
        self.assertEqual((saved, error, tries), (before, ERROR_CARD, 10))
        self.assertEqual(self.wii.play(1), RED)
        # It goes away by itself, as the game is still played, and comes back with the stop buttons.
        self.assertEqual([self.wii.play(250) for _ in range(3)], [RED, RED, NO_BAR])
        self.assertEqual(self.wii.play(1, STOP), RED)
        blocks, _, stopped = self.wii.recorded()
        self.assertEqual((blocks, stopped), (saved, False))

    def test_the_card_goes_after_stopping(self):
        before = self.play(20)
        self.assertEqual(self.wii.play(90, STOP), YELLOW)
        saved, error, _ = self.wii.save(fails=ALL)
        self.assertEqual((saved, error), (before, ERROR_CARD))
        # It stays: the player waits for it to turn green.
        self.assertEqual([self.wii.play(250) for _ in range(4)], [RED] * 4)

    def test_a_card_that_is_slow_to_fail(self):
        self.play(20)
        self.wii.play(250)
        _, error, tries = self.wii.save(fails=ALL, seconds=2.5)
        self.assertEqual((error, tries), (ERROR_CARD, 2))

    def test_a_kernel_that_falls_behind(self):
        self.assertIn(RED, [self.wii.play(250) for _ in range(30)])
        self.assertEqual(self.wii.save(turns=100)[:2], (BLOCKS, 0))
        self.assertEqual(self.wii.recorded()[0], BLOCKS)


if __name__ == "__main__":
    unittest.main()
