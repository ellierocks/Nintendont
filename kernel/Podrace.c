// SPDX-License-Identifier: GPL-2.0-or-later
// The kernel's part of a Podrace recording. The recorder inside the game fills 512-byte blocks in
// memory it shares with the kernel (podrace/shared.h). This adds each finished block to the
// recording's file on the SD card, and sends the game's start through the recorder.
#include "Podrace.h"
#include "Patch.h"
#include "RealDI.h"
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
#define GAME_ENTRY 0x80003100 // GL5E4F revision 0's main.dol

static FIL File;
static u8 *Sector;
static bool Prepared, Writing;
static u32 TestStart, OverSince;
static u32 Saved, Polled, Starts, Changes;

// Loads. In Wii mode the processor is half as fast again as a GameCube's, so the game asks for its
// next piece of the disc sooner than it would there. The kernel's own handling makes each read start
// and end later than the drive does. What the drive sees should be what a GameCube shows it: each
// read is held back by half the time the game took since the last one ended, less what the kernel
// has cost already. Where the kernel cost more than that, the load is late, and later reads are held
// less until it has caught up. Times are in HW_TIMER ticks.
#define TICKS_PER_MS 1898
// Reads further apart than this are not one load's, unless the game's loader was busy all through
// the pause: then the pause is the game working on what it read, up to LONG_GAP. What such a pause
// has over LOAD_GAP is held for a tenth (LONG_SHARE), not half (SHORT_SHARE), both in hundredths:
// the third recording's Diner, with two of them that came to 593 ms, was 10 frames in 172 too slow
// at half, and the second's as much too fast with none of it held.
#define LOAD_GAP (100 * TICKS_PER_MS)
#define LONG_GAP (1500 * TICKS_PER_MS)
#define SHORT_SHARE 50
#define LONG_SHARE 10
#define SEEN_COST 152 // 80 us: DIUpdateRegisters' own wait, and half a turn of the main loop.
#define POLL_COST 47 // 25 us: half the time between two looks at the drive.
#define TURN_COST 19 // 10 us: half a turn of the main loop without its waits, until it is measured.
#define COST_LIMIT (20 * TICKS_PER_MS) // More is the start of the game, which Nintendont slows itself.
#define READ_LIMIT (10000 * TICKS_PER_MS) // A read that takes longer has failed.
#define LEAST_HOLD 19 // 10 us
#define SPIN_HOLD (TICKS_PER_MS / 2) // A hold this long or longer is waited out by the main loop's turns.
#define MOST_HOLD (20 * TICKS_PER_MS) // Where it can't be: nothing else in the main loop runs meanwhile.
#define HOT_GAP (2 * TICKS_PER_MS) // How long after a read the main loop goes on without its waits.

// The shares in use. The load test changes them from pass to pass.
static u32 ShortShare = SHORT_SHARE, LongShare = LONG_SHARE;
static u32 ReadSeen, ReadStart, DriveEnd, ReadEnd, StartCost, EndCost, Debt;
static bool Reading, ReadTimed, Stalled;
// A read the main loop is holding back over its turns (PodraceHolding), from when and for how long.
static bool Holding;
static u32 HoldFrom, HoldTicks;
// Reads that the main loop runs itself (RealDI_DirectStart): whether the game has started, whether
// this read and the last are such, and how long a turn of the main loop takes while they follow one
// another.
static bool Booted, Direct, LastDirect, WasHot, Held;
static u32 LastTurn, TurnTicks, Turns;
// What the log says of each load: time in the drive, the game's time between reads, the time reads
// were held back, and the kernel's cost that no hold could take off.
static struct { u32 reads, direct, drive, between, held, late, start, end; } Load;
// The same for each stretch the game's loader was busy in, which is what Podrace's load check
// compares (Tools/podrace/compare_loads.py, work): when it began and ended, as this loop saw it up
// to a frame late, its first read and the end of its last, and how many pauses between its reads
// were under 50 us, 200 us, 1 ms, 10 ms and 100 ms, or longer.
#define PIECES 16
typedef struct { u32 reads, began, ended, first, last, drive, between, held, pauses[6], longs, longest; } Piece;
static Piece Now, Done[PIECES];
static u32 DoneCount;
static bool InPiece;

static bool Save(void);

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
	if (SETUP->test_starts)
		dbgprintf("Podrace: load test of %u starts of the game\r\n", SETUP->test_starts);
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
	// A reset goes through the apploader's last part first (0x81300000), which is not a start of the game.
	if (GameEntry != GAME_ENTRY)
	{
		dbgprintf("Podrace: %08X is not the game's start\r\n", GameEntry);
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

// Half a turn of the main loop: how long a command waits to be seen, or the drive to be seen done.
static u32 HalfTurn(void)
{
	if (!LastDirect)
		return SEEN_COST;
	return Turns >= 64 ? TurnTicks / Turns / 2 : TURN_COST;
}

// The timer's own waits are far longer than asked, so the end of one is waited for here.
static void Wait(u32 from, u32 ticks)
{
	if (ticks > 2 * TICKS_PER_MS)
		udelay((ticks - TICKS_PER_MS) * 59 / 112); // Ticks to microseconds
	while (TimerDiffTicks(from) < ticks)
		;
}

void PodraceReadSeen(void)
{
	u32 now, gap, seen, cost, want, pay, hold = 0;
	bool within, later = false;

	if (!Prepared)
		return;
	now = read32(HW_TIMER);
	gap = TimerDiffTicks(ReadEnd);
	// The game's loader has been busy since before the last read ended.
	within = InPiece && TimerDiffTicks(Now.began) > gap;
	if (InPiece && !Now.reads++)
		Now.first = now;
	if (ReadTimed && !Stalled && gap < (within ? LONG_GAP : LOAD_GAP))
	{
		seen = HalfTurn();
		cost = seen + StartCost + EndCost;
		gap = gap > seen ? gap - seen : 0;
		// How much longer a GameCube would have taken to ask.
		want = gap < LOAD_GAP ? gap * ShortShare / 100 : LOAD_GAP / 100 * ShortShare + (gap - LOAD_GAP) * LongShare / 100;
		if (InPiece)
		{
			Now.between += gap;
			Now.pauses[gap < 95 ? 0 : gap < 380 ? 1 : gap < TICKS_PER_MS ? 2 : gap < 10 * TICKS_PER_MS ? 3 :
				gap < LOAD_GAP ? 4 : 5]++;
			if (gap >= LOAD_GAP)
			{
				Now.longs += gap;
				if (gap > Now.longest)
					Now.longest = gap;
			}
		}
		Load.reads++;
		Load.between += gap;
		Load.start += StartCost;
		Load.end += EndCost;
		if (want > cost)
		{
			hold = want - cost;
			pay = hold < Debt ? hold : Debt;
			Debt -= pay;
			hold -= pay;
		}
		else
		{
			Debt += cost - want;
			Load.late += cost - want;
		}
		// A long hold is left to the main loop, which goes on with everything else meanwhile. Only
		// a read it runs itself can start later than here.
		later = hold >= SPIN_HOLD && PodraceDirect();
		if (!later && hold > MOST_HOLD)
			hold = MOST_HOLD;
		if (!later && hold >= LEAST_HOLD)
		{
			Wait(now, hold);
			hold = TimerDiffTicks(now);
			Load.held += hold;
			if (InPiece)
				Now.held += hold;
			Held = true;
		}
	}
	else
		Debt = 0;
	Stalled = false;
	Reading = true;
	Direct = false;
	Holding = later;
	if (later)
	{
		HoldFrom = now;
		HoldTicks = hold;
		ReadSeen = ReadStart = DriveEnd = now + hold; // What the drive is told after that is the kernel's cost.
	}
	else
		ReadSeen = ReadStart = DriveEnd = read32(HW_TIMER);
}

bool PodraceHolding(void)
{
	if (!Holding)
		return false;
	if (TimerDiffTicks(HoldFrom) < HoldTicks)
		return true;
	Holding = false;
	Load.held += HoldTicks;
	if (InPiece)
		Now.held += HoldTicks;
	return false;
}

bool PodraceDirect(void)
{
	return Prepared && Booted;
}

void PodraceReadDirect(void)
{
	Direct = true;
	Load.direct++;
}

bool PodraceHot(void)
{
	if (!Prepared)
		return false;
	if (Reading)
		return Direct || Holding;
	return LastDirect && ReadTimed && TimerDiffTicks(ReadEnd) < HOT_GAP;
}

void PodraceReadStarted(void)
{
	ReadStart = read32(HW_TIMER);
}

void PodraceDriveDone(void)
{
	DriveEnd = read32(HW_TIMER);
}

void PodraceReadEnded(void)
{
	if (!Reading)
		return;
	Reading = false;
	ReadEnd = read32(HW_TIMER);
	LastDirect = Direct;
	StartCost = ReadStart - ReadSeen;
	EndCost = ReadEnd - DriveEnd + (Direct ? HalfTurn() : POLL_COST);
	// A timer that wrapped, or a read of the start of the game.
	if (StartCost > COST_LIMIT || EndCost > COST_LIMIT || DriveEnd < ReadStart)
	{
		ReadTimed = false;
		return;
	}
	Load.drive += DriveEnd - ReadStart;
	if (InPiece)
	{
		Now.drive += DriveEnd - ReadStart;
		Now.last = ReadEnd;
	}
	ReadTimed = true;
}

void PodraceUpdate(void)
{
	u32 produced, now, i;
	bool loading, hot, busy;

	if (!Prepared)
		return;
	// A turn of the main loop, while it goes without its waits and nothing was held in it.
	now = read32(HW_TIMER);
	hot = PodraceHot();
	if (hot && WasHot && !Held && now > LastTurn)
	{
		TurnTicks += now - LastTurn;
		Turns++;
	}
	WasHot = hot;
	Held = false;
	LastTurn = now;
	if (TimerDiffTicks(Polled) < 3797) // About 2 ms
		return;
	Polled = now;
	// The SD card holds this loop up for some milliseconds, so it waits for a load to be over.
	loading = Holding || (Reading && TimerDiffTicks(ReadSeen) < READ_LIMIT) || (ReadTimed && TimerDiffTicks(ReadEnd) < LOAD_GAP);
	if (Load.reads && !Reading && TimerDiffTicks(ReadEnd) > 2000 * TICKS_PER_MS)
	{
		dbgprintf("Podrace: load of %u reads, %u direct: %u ms in the drive, %u between, %u held, %u late, %u owed, a read %u us to start and %u to end, a turn %u us\r\n",
			Load.reads, Load.direct, Load.drive / TICKS_PER_MS, Load.between / TICKS_PER_MS, Load.held / TICKS_PER_MS,
			Load.late / TICKS_PER_MS, Debt / TICKS_PER_MS, Load.start / Load.reads * 59 / 112,
			Load.end / Load.reads * 59 / 112, Turns ? TurnTicks / Turns * 59 / 112 : 0);
		// Keep the measure of a turn to the last few thousand.
		if (Turns > 4096)
		{
			TurnTicks /= 4;
			Turns /= 4;
		}
		memset32(&Load, 0, sizeof(Load));
		for (i = 0; i < DoneCount; i++)
		{
			const Piece *p = &Done[i];
			dbgprintf("Podrace: busy %u ms, %u before its %u reads and %u after: %u in the drive, %u between, %u held, pauses %u %u %u %u %u %u, the long ones %u ms and the longest %u\r\n",
				(p->ended - p->began) / TICKS_PER_MS, p->reads ? (p->first - p->began) / TICKS_PER_MS : 0, p->reads,
				p->reads ? (p->ended - p->last) / TICKS_PER_MS : 0, p->drive / TICKS_PER_MS,
				p->between / TICKS_PER_MS, p->held / TICKS_PER_MS, p->pauses[0], p->pauses[1], p->pauses[2],
				p->pauses[3], p->pauses[4], p->pauses[5], p->longs / TICKS_PER_MS, p->longest / TICKS_PER_MS);
		}
		DoneCount = 0;
		Stalled = true;
	}
	sync_before_read((void*)PODRACE_STATE, sizeof(PodraceState));
	Booted = STATE->booted != 0;
	// Each start of the game in the load test has its pass's shares from its first read on.
	i = STATE->boot / TEST_PARTS;
	if (SETUP->test_starts && Booted && TestStart != STATE->boot + 1 && i < MOST_PASSES)
	{
		TestStart = STATE->boot + 1;
		ShortShare = SETUP->test_shares[i][0];
		LongShare = SETUP->test_shares[i][1];
	}
	// The game's loader starts or ends a stretch of work.
	busy = STATE->busy != 0;
	if (busy && !InPiece)
	{
		memset32(&Now, 0, sizeof(Now));
		Now.began = now;
		InPiece = true;
	}
	else if (!busy && InPiece)
	{
		Now.ended = now;
		InPiece = false;
		if (DoneCount < PIECES)
			memcpy(&Done[DoneCount++], &Now, sizeof(Now));
	}
	if (!loading && (STATE->patched != Changes || STATE->boot + STATE->booted != Starts))
	{
		Changes = STATE->patched;
		Starts = STATE->boot + STATE->booted;
		dbgprintf("Podrace: start %u of the game, changes made %02X\r\n", Starts, Changes);
		if (SETUP->test_starts)
			dbgprintf("Podrace: load test, start %u of %u, pass %u: short pauses held for %u in 100, long ones for %u\r\n",
				Starts, SETUP->test_starts, STATE->boot / TEST_PARTS + 1, ShortShare, LongShare);
		Stalled = true;
	}
	produced = STATE->produced;
	if (!Writing || produced == Saved)
		return;
	// A disc read is not to wait for the SD card. While the game loads, let blocks wait too, unless the
	// recorder is getting far ahead or has been stopped.
	if (DI_IRQ)
	{
		Polled -= 3322; // Look again in a quarter of a millisecond.
		return;
	}
	if ((STATE->busy || loading) && !STATE->stopped && produced - Saved < PODRACE_BLOCKS / 2)
		return;
	Stalled = true;
	Save();
}

static bool Save(void)
{
	const Block *block = RING + Saved % PODRACE_BLOCKS;
	UINT wrote;
	s32 res;

	sync_before_read((void*)block, 512);
	memcpy(Sector, block, 512);
	block = (const Block*)Sector;
	if (block->magic != DATA || block->seq != Saved || block->run != SETUP->run)
	{
		Fail("the next block is not in memory", block->seq);
		return false;
	}
	if (Saved >= SETUP->limit)
	{
		Fail("the recording is full", 0);
		return false;
	}
	res = f_write(&File, Sector, 512, &wrote);
	if (res == FR_OK && wrote != 512)
		res = -1;
	if (res == FR_OK)
		res = f_sync(&File);
	if (res != FR_OK)
	{
		Fail("can't write to the SD card", res);
		return false;
	}
	++Saved;
	Tell(0);
	return true;
}

const char *PodraceTestCard(void)
{
	// The memory card is asked for before PodraceInit.
	sync_before_read((void*)PODRACE_SETUP, sizeof(PodraceSetup));
	return SETUP->magic == PODRACE_MAGIC && SETUP->test_starts ? PODRACE_TEST_CARD : NULL;
}

bool PodraceTestOver(void)
{
	// Stopped, or the recording has failed, so the rest would be for nothing. STATE is as
	// PodraceUpdate last read it.
	if (!Prepared || !SETUP->test_starts || !(STATE->error || (STATE->stopped && (!Writing || Saved == STATE->produced))))
	{
		OverSince = 0;
		return false;
	}
	if (!OverSince)
		OverSince = read32(HW_TIMER) | 1;
	return TimerDiffTicks(OverSince) > 5000 * TICKS_PER_MS;
}

void PodraceClose(void)
{
	// The console is going off or back to the menu: keep the blocks that were waiting for a load to end.
	if (Writing)
	{
		sync_before_read((void*)PODRACE_STATE, sizeof(PodraceState));
		while (Writing && STATE->produced != Saved && STATE->produced - Saved <= PODRACE_BLOCKS)
			Save();
	}
	if (Writing)
		f_close(&File);
	Writing = false;
}
