// SPDX-License-Identifier: GPL-2.0-or-later
// Memory that the loader, the kernel and the recorder inside the game share. It is in the Wii's
// second block of memory, which the game cannot see, in a part Nintendont leaves unused when it
// plays the real disc.
//
// The kernel reads and writes it at these addresses. The PowerPC adds 0x80000000, or 0xC0000000 to
// go around its cache. Each side flushes what it writes, and no cache line is written by both.
#pragma once
#include "journal.h"

#define PODRACE_BASE 0x12900000u
#define PODRACE_CODE_SIZE 0x3000u  // The recorder, as resident.bin
#define PODRACE_STACK 0x12904000u  // Its stack while the game starts, downwards from here
#define PODRACE_SETUP 0x12904000u
#define PODRACE_STATE 0x12904080u
#define PODRACE_LINK 0x129040c0u
#define PODRACE_RING 0x12904100u
#define PODRACE_BLOCKS 64  // The recorder can get this far ahead of the SD card
#define PODRACE_END (PODRACE_RING + PODRACE_BLOCKS * 512)

#define PODRACE_MAGIC 0x504f4452u  // PODR
#define PODRACE_HOOKS 4
#define PODRACE_TEST_CARD "/podrace/loadtest.raw"  // The load test's blank memory card, an image on the SD card

// The start of resident.bin.
typedef struct
{
  uint32_t magic;
  uint32_t entry;                 // Where the game's start goes through
  uint32_t hooks[PODRACE_HOOKS];  // The kernel makes a jump to each, within reach of the game's code
} PodraceCode;

// From the loader, once the recording's file is ready.
typedef struct
{
  uint32_t magic;
  uint32_t run, started;
  uint32_t first;  // The file's sector that block 0 goes to, after the header and the saves
  uint32_t limit;  // How many blocks the file has room for
  uint32_t test_starts;  // How many starts of the game the load test takes, or 0 when someone plays
  uint8_t test_shares[MOST_PASSES][2];  // As in the recording's header
  char path[64];  // On the SD card, from its root
} PodraceSetup;
_Static_assert(sizeof(PodraceSetup) == 128, "four cache lines");

// The recorder's.
typedef struct
{
  uint32_t run, started, limit;
  volatile uint32_t produced;  // Blocks finished, each flushed before this counts it
  uint32_t frame, boot, cost, held, stopped, error;
  uint32_t busy;     // The game is loading, so the SD card can wait
  uint32_t booted;   // The game has started at least once
  uint32_t patched;  // A bit for each change made to the game, in the order of resident.c
  uint32_t reserved[3];
} PodraceState;
_Static_assert(sizeof(PodraceState) == 64, "two cache lines");

// The kernel's.
typedef struct
{
  volatile uint32_t saved;  // Blocks on the SD card
  volatile uint32_t error;  // Not zero once writing has failed
  uint32_t entry;           // The game's own start
  uint32_t stubs;           // The jumps to the hooks, 16 bytes each
  uint32_t reserved[4];
} PodraceLink;
_Static_assert(sizeof(PodraceLink) == 32, "one cache line");

enum
{
  PODRACE_ERROR_FULL = 10,  // The recorder got PODRACE_BLOCKS ahead, or the file is full
  PODRACE_ERROR_CARD = 11   // The kernel could not write to the SD card
};
