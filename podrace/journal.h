// SPDX-License-Identifier: GPL-2.0-or-later
// The recording that Podrace reads, as podrace.dol writes it on a GameCube
// (https://github.com/ellierocks/podrace, Tools/podrace/dol/journal.h). Keep the two the same.
#pragma once
#include <stdint.h>

// All fields in the file are big endian. The first sector is a run descriptor.
enum
{
  QUICK_SECTORS = 4096,
  SECTORS = 32768,
  MAX_SAVE_SECTORS = 1024,
  PAYLOAD = 448,
  CARD_FLAG_PROBED = 1,
  FAST_PADS = 2,  // In card_flags too: controllers were sampled every millisecond.
  NO_MOVIE = 4,   // In a block's flags: the title screen's movie can't play.
  WII_MODE = 8,   // In card_flags: the game ran in Wii mode, from this Nintendont.
  SLOW_READS = 16,  // In card_flags, in Wii mode: disc reads went through Nintendont's read thread. Only the first builds could.
  // 32 is taken: a build that was never published showed each frame as soon as it was drawn.
  LOAD_TEST = 64  // In card_flags: the recorder played this by itself to time loads (load-test.h). It is not a run.
};
enum
{
  TEST_PARTS = 4,  // Starts of the game that make a pass of the load test
  MOST_PASSES = 20
};
// Every time in a recording is in ticks of the GameCube's time base, 40500000 a second. In Wii mode
// the time base runs at 60750000, a quarter of the faster bus, so what is read from it is scaled.
#define CLOCK 40500000u
#define WII_TICKS(t) ((t) * 2 / 3)
typedef struct
{
  uint32_t magic, run, started, sectors;
  uint32_t clock, console, processor, flipper;
  char disc[8];
  uint16_t card_mbits;
  uint16_t save_sectors;
  uint32_t save_bytes;
  uint32_t card_flags;
  uint8_t drive_date[4];
  uint32_t frames_60;
  uint32_t recorder;  // With WII_MODE, the app's version (app/meta.xml). Versions 1 to 5 all wrote 1.
  // The Gecko codes that were on, as the text of a codes.ini with only those in it, in the sectors
  // after the saves'. The blocks come after both.
  uint16_t code_sectors;
  uint16_t unused;
  uint32_t code_bytes;
  // Only with LOAD_TEST: how many starts of the game the test was to have, and for each pass of
  // TEST_PARTS starts the share, in hundredths, that reads were held back for of the game's time
  // before them: of its first 100 ms, and of what a longer pause has over that. Only Podrace for Wii
  // holds reads, so they are 0 from podrace.dol.
  uint32_t test_starts;
  uint8_t test_shares[MOST_PASSES][2];
  uint8_t reserved[396];
} Header;
_Static_assert(sizeof(Header) == 512, "header sector size");

// What the game had at one step. A block's events hold the bytes that changed since the event before.
typedef struct
{
  uint8_t level, target, load, music;
  uint8_t pads[2][8];
  uint8_t animations[2];
  uint8_t card;
  uint8_t pushes[8];
} Step;
_Static_assert(sizeof(Step) == 31, "one mask bit per byte");
// An event: steps since the block's first step (1 byte), a mask (4 bytes, big endian), the time
// base if its top bit is set (4 bytes), then the bytes of Step whose bits are set, lowest first. The
// first event in a block has all of them.
enum
{
  TICK = 1u << 31,
  EVENT = 5 + 4 + sizeof(Step),
  STEPS = 250
};

typedef struct
{
  uint32_t magic, run, seq, first, boot, level;
  uint8_t hearts[2], timing, snapshots;
  uint32_t rng, random, seed;
  uint32_t cost;
  uint8_t count, busy, music, flags;
  // PAD1 events grow forward. DVD snapshots grow backward in the unused tail.
  union
  {
    uint8_t events[PAYLOAD];
    uint32_t totals[PAYLOAD / 4];
  };
  uint32_t length, positions[2], crc;
} Block;
_Static_assert(sizeof(Block) == 512, "sector size");

#define MAGIC 0x50524731u  // PRG1
#define DATA 0x50414431u   // PAD1
#define EMPTY 0x50414430u  // PAD0, in a sector kept for a block that was never written

static inline uint32_t block_crc(const Block* b)
{
  const uint8_t* bytes = (const uint8_t*)b;
  uint32_t crc = ~0u;
  int i, j;
  for (i = 0; i < 508; i++)
  {
    crc ^= bytes[i];
    for (j = 0; j < 8; j++)
      crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
  }
  return ~crc;
}
