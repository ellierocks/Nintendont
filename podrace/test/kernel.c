// SPDX-License-Identifier: GPL-2.0-or-later
// The Wii's ARM processor, for recording.py: the kernel's part of the recorder and its file system as
// they are built for the app, on an SD card that is a file and can be made to fail. A Linux program for
// qemu-armeb, with no C library but the one the kernel has.
#include "global.h"
#include "common.h"
#include "diskio.h"
#include "Patch.h"
#include "Podrace.h"
#include "SDI.h"
#include "string.h"
#include "usbstorage.h"
#include "../shared.h"

enum {
	EXIT = 1, READ = 3, WRITE = 4, MMAP2 = 192,
	SHARED = 0x11, // MAP_SHARED | MAP_FIXED
	ANONYMOUS = 0x32, // MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS
	EVERY_OTHER = 1, ALL = 2 // For Fails
};
#define CARD_AT ((u8*)0x40000000)
#define CARD_SIZE (64 << 20)
#define TIMER (*(vu32*)HW_TIMER)
#define TICKS_PER_MS 1898

extern u32 s_size;
bool DI_IRQ, access_led;
static u32 Fails, FailTime, Tries;

static u32 sys(u32 number, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f)
{
	register u32 r0 asm("r0") = a;
	register u32 r1 asm("r1") = b;
	register u32 r2 asm("r2") = c;
	register u32 r3 asm("r3") = d;
	register u32 r4 asm("r4") = e;
	register u32 r5 asm("r5") = f;
	register u32 r7 asm("r7") = number;
	asm volatile("swi 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
	return r0;
}

static void map(u32 address, u32 size, u32 how, u32 file)
{
	if (sys(MMAP2, address, size, 3, how, file, 0) != address)
		sys(EXIT, 2, 0, 0, 0, 0, 0);
}

/** What the kernel has elsewhere. **/
bool sdio_ReadSectors(sec_t sector, sec_t count, void *buffer)
{
	memcpy(buffer, CARD_AT + sector * 512, count * 512);
	return true;
}

bool sdio_WriteSectors(sec_t sector, sec_t count, const void *buffer)
{
	Tries++;
	if (Fails == ALL || (Fails == EVERY_OTHER && Tries % 2))
	{
		TIMER += FailTime * 10 * TICKS_PER_MS;
		return false;
	}
	memcpy(CARD_AT + sector * 512, buffer, count * 512);
	return true;
}

void *malloca(u32 size, u32 align)
{
	static u8 memory[512] ALIGNED(32);
	return size <= sizeof(memory) ? memory : NULL;
}

u32 PatchCopy(const u8 *code, const u32 size) { return 0x3000 - size; }
void PatchJmpToMEM2(u32 to, u32 from) {}
void sync_before_read(void *at, int size) {}
void sync_after_write(void *at, int size) {}
void udelay(int us) {}
u32 GetCurrentTime(void) { return 0; }
struct tm { int sec, min, hour, day, month, year, more[3]; };
struct tm *gmtime(u32 *time)
{
	static struct tm now = {0, 0, 0, 1, 0, 127};
	return &now;
}
int dbgprintf(const char *format, ...) { return 0; }
bool USBStorage_ReadSectors(u32 sector, u32 count, void *buffer) { return false; }
bool USBStorage_WriteSectors(u32 sector, u32 count, const void *buffer) { return false; }

// The first two bytes in are the files of the memory both processors share and of the SD card. Every three
// after that are how many turns of the kernel's main loop to do, 3 ms apart, which of the card's writes
// fail in them, and how many hundredths of a second that takes. Each three words out are the blocks saved,
// the error, and how often a write was tried.
void _start(void)
{
	static const WCHAR root[] = {'/', 0};
	static FATFS card;
	PodraceLink *link = (PodraceLink*)PODRACE_LINK;
	u8 files[2], in[3];

	sys(READ, 0, (u32)files, 2, 0, 0, 0);
	map(PODRACE_BASE, 0x10000, SHARED, files[0]);
	map((u32)CARD_AT, CARD_SIZE, SHARED, files[1]);
	map(HW_REG_BASE, 0x1000, ANONYMOUS, -1);
	map(0, 0x1000, ANONYMOUS, -1);
	write32(0, 0x474C3545); // GL5E4F, where the kernel looks for the disc's name
	write32(4, 0x34460000);
	TIMER = 0xfff00000; // It wraps after half a second.
	SetDiskFunctions(0);
	s_size = 512;
	if (f_mount(&card, root, 1) != FR_OK)
		sys(EXIT, 3, 0, 0, 0, 0, 0);
	PodraceInit();
	PodraceEntry(0x80003100);
	do
	{
		u32 out[3] = {link->saved, link->error, Tries};
		sys(WRITE, 1, (u32)out, sizeof(out), 0, 0, 0);
		Tries = 0;
		if (sys(READ, 0, (u32)in, sizeof(in), 0, 0, 0) != sizeof(in))
			break;
		Fails = in[1];
		FailTime = in[2];
		for (; in[0]; in[0]--)
		{
			TIMER += 3 * TICKS_PER_MS;
			PodraceUpdate();
		}
	} while (true);
	PodraceClose();
	sys(EXIT, 0, 0, 0, 0, 0, 0);
}
