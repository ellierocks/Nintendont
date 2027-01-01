// SPDX-License-Identifier: GPL-2.0-or-later
// The kernel's part of a Podrace recording. The recorder inside the game fills 512-byte blocks in
// memory it shares with the kernel (podrace/shared.h). This adds each finished block to the
// recording's file on the SD card, and sends the game's start through the recorder.
#include "Podrace.h"
#include "Patch.h"
#include "alloc.h"
#include "common.h"
#include "debug.h"
#include "ff_utf8.h"
#include "string.h"
#include "../podrace/shared.h"

extern bool DI_IRQ;

#define CODE ((const PodraceCode*)PODRACE_BASE)
#define SETUP ((const PodraceSetup*)PODRACE_SETUP)
#define STATE ((const PodraceState*)PODRACE_STATE)
#define LINK ((PodraceLink*)PODRACE_LINK)
#define RING ((const Block*)PODRACE_RING)

static FIL File;
static u8 *Sector;
static bool Prepared, Writing;
static u32 Saved, Polled, Starts, Changes;

static void Tell(u32 Error)
{
	LINK->saved = Saved;
	LINK->error = Error;
	sync_after_write(LINK, sizeof(PodraceLink));
}

static void Fail(const char *Why, s32 Code)
{
	dbgprintf("Podrace: %s (%d) at block %u\r\n", Why, Code, Saved);
	Writing = false;
	Tell(PODRACE_ERROR_CARD);
}

void PodraceInit(void)
{
	s32 res;

	memset32(LINK, 0, sizeof(PodraceLink));
	sync_after_write(LINK, sizeof(PodraceLink));
	sync_before_read((void*)PODRACE_BASE, 0x20);
	sync_before_read((void*)PODRACE_SETUP, sizeof(PodraceSetup));
	Prepared = CODE->magic == PODRACE_MAGIC && SETUP->magic == PODRACE_MAGIC;
	if (!Prepared)
	{
		dbgprintf("Podrace: no recording was set up\r\n");
		return;
	}
	Sector = (u8*)malloca(512, 32);
	res = f_open_char(&File, SETUP->path, FA_READ | FA_WRITE | FA_OPEN_EXISTING);
	if (res == FR_OK)
	{
		if (f_size(&File) != (FSIZE_t)SETUP->first * 512)
			res = -1;
		else
			res = f_lseek(&File, f_size(&File));
	}
	dbgprintf("Podrace: run %u in %s\r\n", SETUP->run, SETUP->path);
	if (res != FR_OK)
	{
		Fail("can't open the recording", res);
		return;
	}
	Writing = true;
}

u32 PodraceEntry(u32 GameEntry)
{
	static const u8 Blank[PODRACE_HOOKS * 16] = {0};
	u32 i, stubs;

	if (!Prepared)
		return GameEntry;
	// Only the game the recorder was made for: GL5E4F, disc 0, revision 0.
	sync_before_read((void*)0, 0x20);
	if (read32(0) != 0x474C3545 || read32(4) != 0x34460000)
	{
		dbgprintf("Podrace: not the game the recorder knows\r\n");
		return GameEntry;
	}
	stubs = PatchCopy(Blank, sizeof(Blank));
	for (i = 0; i < PODRACE_HOOKS; i++)
		PatchJmpToMEM2(CODE->hooks[i], stubs + i * 16);
	LINK->entry = GameEntry;
	LINK->stubs = stubs | 0x80000000;
	sync_after_write(LINK, sizeof(PodraceLink));
	dbgprintf("Podrace: game starts at %08X, through %08X, hooks at %08X\r\n", GameEntry, CODE->entry, stubs);
	return CODE->entry;
}

void PodraceUpdate(void)
{
	const Block *block;
	u32 produced;
	UINT wrote;
	s32 res;

	if (!Prepared || TimerDiffTicks(Polled) < 3797) // About 2 ms
		return;
	Polled = read32(HW_TIMER);
	sync_before_read((void*)PODRACE_STATE, sizeof(PodraceState));
	if (STATE->patched != Changes || STATE->boot + STATE->booted != Starts)
	{
		Changes = STATE->patched;
		Starts = STATE->boot + STATE->booted;
		dbgprintf("Podrace: start %u of the game, changes made %02X\r\n", Starts, Changes);
	}
	produced = STATE->produced;
	if (!Writing || produced == Saved)
		return;
	// A disc read is not to wait for the SD card. While the game loads, let blocks wait too, unless the
	// recorder is getting far ahead or has been stopped.
	if (DI_IRQ)
		return;
	if (STATE->busy && !STATE->stopped && produced - Saved < PODRACE_BLOCKS / 2)
		return;
	block = RING + Saved % PODRACE_BLOCKS;
	sync_before_read((void*)block, 512);
	memcpy(Sector, block, 512);
	block = (const Block*)Sector;
	if (block->magic != DATA || block->seq != Saved || block->run != SETUP->run)
	{
		Fail("the next block is not in memory", block->seq);
		return;
	}
	if (Saved >= SETUP->limit)
	{
		Fail("the recording is full", 0);
		return;
	}
	res = f_write(&File, Sector, 512, &wrote);
	if (res == FR_OK && wrote != 512)
		res = -1;
	if (res == FR_OK)
		res = f_sync(&File);
	if (res != FR_OK)
	{
		Fail("can't write to the SD card", res);
		return;
	}
	++Saved;
	Tell(0);
}

void PodraceClose(void)
{
	if (Writing)
		f_close(&File);
	Writing = false;
}
