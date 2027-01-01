// SPDX-License-Identifier: GPL-2.0-or-later
// Gets a Podrace recording ready before LEGO Star Wars starts: the file on the SD card with the run's
// header and the saves that were on the memory card, and the recorder that runs inside the game. From
// Podrace's podrace.dol (Tools/podrace/dol/card.c), which does this on a GameCube.
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/machine/processor.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "global.h"
#include "font.h"
#include "FPad.h"
#include "ff_utf8.h"
#include "diskio.h"
#include "grrlib.h"
#include "podrace.h"
#include "podrace_resident_bin.h"
#include "shared.h"

#define ROOT "sd:/podrace/replays"
#define CACHED 0x80000000u

extern u32 __SYS_GetRTC(u32 *gctime);
extern FATFS *devices[2];

/** What the screen says, redrawn whole each time. **/
#define LINES 14
static char lines[LINES][96];
static u32 colors[LINES];
static int count;

static void show(void)
{
	int i;
	ClearScreen();
	PrintFormat(DEFAULT_SIZE, BLACK, MENU_POS_X, MENU_POS_Y,
		"Podrace for Wii, recorder %u  -  experimental console recording", RECORDER);
	for (i = 0; i < count; i++)
		PrintFormat(DEFAULT_SIZE, colors[i], MENU_POS_X, MENU_POS_Y + 20 * (i + 2), "%s", lines[i]);
	GRRLIB_Render();
	ClearScreen();
}

static void say(u32 color, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void say(u32 color, const char *format, ...)
{
	va_list args;
	if (count == LINES)
		return;
	va_start(args, format);
	vsnprintf(lines[count], sizeof(lines[count]), format, args);
	va_end(args);
	colors[count++] = color;
	show();
}

void PodraceRefuse(const char *why)
{
	say(MAROON, "%s", why);
	say(BLACK, "Returning to the Homebrew Channel in 10 seconds.");
	sleep(10);
	ExitToLoader(1);
}

/** The saves on the memory card in slot A, as podrace.dol packs them. **/
static u8 card_workarea[CARD_WORKAREA] ATTRIBUTE_ALIGN(32);
static u8 card_block[8192] ATTRIBUTE_ALIGN(32);

// A save's 64-byte entry in the card's directory, which a GCI file starts with. This libogc only gives
// it in pieces, and not how many times the save was copied.
static void directory_entry(u8 *out, u8 permissions, const card_stat *stat, const card_file *file)
{
	const u16 first = file->iblock, blocks = (u16)(stat->len / 8192u), unused = 0xffff;

	memset(out, 0, 64);
	memcpy(out, stat->gamecode, 4);
	memcpy(out + 4, stat->company, 2);
	out[6] = 0xff;
	out[7] = stat->banner_fmt;
	memcpy(out + 8, stat->filename, 32);
	memcpy(out + 0x28, &stat->time, 4);
	memcpy(out + 0x2c, &stat->icon_addr, 4);
	memcpy(out + 0x30, &stat->icon_fmt, 2);
	memcpy(out + 0x32, &stat->icon_speed, 2);
	out[0x34] = permissions;
	memcpy(out + 0x36, &first, 2);
	memcpy(out + 0x38, &blocks, 2);
	memcpy(out + 0x3a, &unused, 2);
	memcpy(out + 0x3c, &stat->comment_addr, 4);
}

// Probe and mount Slot A strictly read-only, copying only GL5E (LEGO Star Wars) save files as packed
// GCI records (the 64-byte directory entry + raw save blocks).
static void read_slot_a_saves(u16 *out_mbits, u8 **out_data, u32 *out_bytes, u16 *out_sectors)
{
	s32 mem_size = 0, sect_size = 0, ret = CARD_ERROR_BUSY, r;
	u8 *buf = NULL;
	u32 used = 0, cap = 0, saves = 0, off;
	const u32 max_bytes = MAX_SAVE_SECTORS * 512u;
	card_dir dir;
	int i;

	*out_mbits = 0;
	*out_data = NULL;
	*out_bytes = 0;
	*out_sectors = 0;

	CARD_Init(NULL, NULL);
	for (i = 0; i < 60 && ret == CARD_ERROR_BUSY; ++i)
	{
		ret = CARD_ProbeEx(CARD_SLOTA, &mem_size, &sect_size);
		if (ret == CARD_ERROR_BUSY)
			VIDEO_WaitVSync();
	}
	if (ret != CARD_ERROR_READY || mem_size < 4 || mem_size > 128 || sect_size != 8192)
	{
		say(BLACK, "Slot A: no memory card.");
		return;
	}
	*out_mbits = (u16)mem_size;
	ret = CARD_Mount(CARD_SLOTA, card_workarea, NULL);
	if (ret < 0)
	{
		CARD_Unmount(CARD_SLOTA);
		say(BLACK, "Slot A: %u-block card (unreadable, error %d).", (unsigned)(mem_size * 16 - 5), (int)ret);
		return;
	}

	for (r = CARD_FindFirst(CARD_SLOTA, &dir, true); r == CARD_ERROR_READY; r = CARD_FindNext(&dir))
	{
		card_stat entry;
		card_file file;
		u32 data_len, rec_len;
		bool read_ok = true;
		u8 permissions = 0;

		if (memcmp(dir.gamecode, "GL5E", 4) != 0)
			continue;
		if (CARD_GetStatus(CARD_SLOTA, (s32)dir.fileno, &entry) != CARD_ERROR_READY)
			continue;
		// FindFirst and FindNext leave the directory entry's permissions unset.
		if (CARD_GetAttributes(CARD_SLOTA, (s32)dir.fileno, &permissions) != CARD_ERROR_READY)
			continue;
		if (memcmp(entry.gamecode, "GL5E", 4) != 0 || entry.len == 0 || entry.len % 8192u ||
			entry.len > 2043u * 8192u)
			continue;
		data_len = entry.len;
		rec_len = 64u + data_len;
		if (rec_len > max_bytes - used)
		{
			say(BLACK, "Slot A: more saves than %u KiB, leaving the rest.", (unsigned)(max_bytes / 1024));
			break;
		}
		if (CARD_OpenEntry(CARD_SLOTA, &dir, &file) != CARD_ERROR_READY)
			continue;
		if (file.len != (s32)data_len)
		{
			CARD_Close(&file);
			continue;
		}
		if (used + rec_len > cap)
		{
			u8 *next = realloc(buf, used + rec_len);
			if (!next)
			{
				CARD_Close(&file);
				break;
			}
			buf = next;
			cap = used + rec_len;
		}
		directory_entry(buf + used, permissions, &entry, &file);
		for (off = 0; off < data_len; off += 8192u)
		{
			if (CARD_Read(&file, card_block, 8192u, off) != CARD_ERROR_READY)
			{
				read_ok = false;
				break;
			}
			memcpy(buf + used + 64u + off, card_block, 8192u);
		}
		CARD_Close(&file);
		if (read_ok)
		{
			used += rec_len;
			++saves;
		}
	}
	CARD_Unmount(CARD_SLOTA);
	if (used > 0)
	{
		*out_data = buf;
		*out_bytes = used;
		*out_sectors = (u16)((used + 511u) / 512u);
		say(BLACK, "Slot A: %u-block card, %u save%s of this game (%u KiB).", (unsigned)(mem_size * 16 - 5),
			(unsigned)saves, saves == 1 ? "" : "s", (unsigned)((used + 1023u) / 1024u));
	}
	else
	{
		free(buf);
		say(BLACK, "Slot A: %u-block card, no saves of this game.", (unsigned)(mem_size * 16 - 5));
	}
}

/** The SD card. **/
// What FatFs said of the last thing that failed, shown with the refusal: nothing else can say why
// on a Wii.
static FRESULT sd_error;

static bool sd_ok(FRESULT res)
{
	if (res != FR_OK)
		sd_error = res;
	return res == FR_OK;
}

static void refuse_sd(const char *why) __attribute__((noreturn));
static void refuse_sd(const char *why)
{
	char line[96];
	snprintf(line, sizeof(line), "%s (SD error %d)", why, (int)sd_error);
	PodraceRefuse(line);
}

static bool mkdir_ok(const char *path)
{
	FRESULT res = f_mkdir_char(path);
	return res == FR_EXIST || sd_ok(res);
}

// The highest run number among the recordings on the card, which are
// podrace/replays/YYYY-MM/YYYYMMDD_HHMMSS_NNNNNN.podrace.
static bool last_run(u32 *run)
{
	DIR root, month;
	FILINFO info;
	char folder[64];

	if (!sd_ok(f_opendir_char(&root, ROOT)))
		return false;
	while (f_readdir(&root, &info) == FR_OK && info.fname[0])
	{
		char name[16];
		strncpy(name, wchar_to_char(info.fname), sizeof(name) - 1);
		name[sizeof(name) - 1] = 0;
		if (strlen(name) != 7 || name[4] != '-' || strspn(name, "0123456789-") != 7)
			continue;
		snprintf(folder, sizeof(folder), ROOT "/%s", name);
		if (!sd_ok(f_opendir_char(&month, folder)))
		{
			f_closedir(&root);
			return false;
		}
		while (f_readdir(&month, &info) == FR_OK && info.fname[0])
		{
			unsigned date, clock, n;
			int end = 0;
			const char *file = wchar_to_char(info.fname);
			if (sscanf(file, "%8u_%6u_%9u.podrace%n", &date, &clock, &n, &end) == 3 && end && !file[end] &&
				n > *run)
				*run = n;
		}
		f_closedir(&month);
	}
	f_closedir(&root);
	return *run < 999999999;
}

static u32 time_60_frames(void)
{
	u32 start;
	int i;
	VIDEO_WaitVSync();
	start = gettick();
	for (i = 0; i < 60; ++i)
		VIDEO_WaitVSync();
	return WII_TICKS(gettick() - start);
}

void PodracePrepare(const u8 *disc)
{
	static const WCHAR sd[] = {'s', 'd', ':', 0};
	Header *sector;
	PodraceSetup *setup = (PodraceSetup*)(CACHED + PODRACE_SETUP);
	PodraceState *state = (PodraceState*)(CACHED + PODRACE_STATE);
	FATFS *fs;
	DWORD clusters;
	FIL file;
	UINT wrote;
	u32 run = 0, bias = 0, rtc = 0, frames_60, free_mb, save_bytes = 0, i, first;
	u16 card_mbits = 0, save_sectors = 0;
	u8 *saves = NULL;
	char month[48], stamp[24], path[96];
	time_t now;
	struct tm *t;
	bool ok, opened;

	count = 0;
	if (memcmp(disc, "GL5E4F", 6) || disc[6] || disc[7])
		PodraceRefuse("This needs the original USA LEGO Star Wars disc (GL5E4F, revision 0).");
	if (podrace_resident_bin_size > PODRACE_CODE_SIZE)
		PodraceRefuse("The recorder is too large for its place.");
	say(BLACK, "LEGO Star Wars, USA, revision 0.");
	frames_60 = time_60_frames();

	if (!devices[DEV_SD])
		PodraceRefuse("No SD card. The recording goes on the card in the front slot.");
	if (!mkdir_ok("sd:/podrace") || !mkdir_ok(ROOT) || !last_run(&run))
		refuse_sd("Can't read podrace/replays on the SD card.");
	if (!sd_ok(f_getfree(sd, &clusters, &fs)))
		refuse_sd("Can't tell how much room the SD card has.");
	free_mb = (u32)((u64)clusters * fs->csize * fs->ssize >> 20);
	// A minute of play takes some 25 KiB, resets and all.
	if (free_mb < 17)
		PodraceRefuse("The SD card needs 17 MiB free, for up to 10 hours.");

	__SYS_GetRTC(&rtc);
	if (CONF_GetCounterBias(&bias) >= 0)
		rtc += bias;
	now = (time_t)rtc + 946684800;
	t = gmtime(&now);
	if (!t || t->tm_year < 100 || t->tm_year > 199)
	{
		now = 946684800;
		t = gmtime(&now);
	}
	strftime(month, sizeof(month), ROOT "/%Y-%m", t);
	strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", t);
	if (!mkdir_ok(month))
		refuse_sd("Can't make this month's folder on the SD card.");

	read_slot_a_saves(&card_mbits, &saves, &save_bytes, &save_sectors);

	++run;
	snprintf(path, sizeof(path), "%s/%s_%06u.podrace", month, stamp, (unsigned)run);
	first = 1 + save_sectors;
	sector = (Header*)memalign(32, 512);
	ok = opened = sector && sd_ok(f_open_char(&file, path, FA_WRITE | FA_CREATE_NEW));
	for (i = 0; i < first && ok; i++)
	{
		memset(sector, 0, 512);
		if (i == 0)
		{
			sector->magic = MAGIC;
			sector->run = run;
			sector->started = (u32)now;
			// The file grows as the game goes, like one podrace.dol has cut down to what it used.
			sector->sectors = SECTORS;
			sector->clock = CLOCK;
			sector->console = *(vu32*)0x8000002c;
			sector->processor = mfpvr();
			sector->flipper = *(vu32*)0xcc00302c;
			memcpy(sector->disc, "GL5E4F", 6);
			sector->card_mbits = card_mbits;
			sector->save_sectors = save_sectors;
			sector->save_bytes = save_bytes;
			sector->card_flags = CARD_FLAG_PROBED | FAST_PADS | WII_MODE;
			sector->frames_60 = frames_60;
			sector->recorder = RECORDER;
		}
		else
		{
			u32 off = (i - 1) * 512u;
			u32 left = off < save_bytes ? save_bytes - off : 0;
			memcpy(sector, saves + off, left > 512u ? 512u : left);
		}
		ok = sd_ok(f_write(&file, sector, 512, &wrote)) && wrote == 512;
	}
	free(saves);
	free(sector);
	if (opened)
		ok = sd_ok(f_close(&file)) && ok;
	if (!ok)
		refuse_sd("Can't write the recording to the SD card. Is it locked?");
	FlushDevices();

	// The recorder, and what it and the kernel need to know.
	memset((void*)(CACHED + PODRACE_BASE), 0, PODRACE_END - PODRACE_BASE);
	memcpy((void*)(CACHED + PODRACE_BASE), podrace_resident_bin, podrace_resident_bin_size);
	setup->magic = PODRACE_MAGIC;
	setup->run = run;
	setup->started = (u32)now;
	setup->first = first;
	setup->limit = SECTORS - first;
	strncpy(setup->path, path + 3, sizeof(setup->path) - 1);  // From the card's root, for the kernel
	state->run = run;
	state->started = (u32)now;
	state->limit = SECTORS - first;
	DCFlushRange((void*)(CACHED + PODRACE_BASE), PODRACE_END - PODRACE_BASE);
	ICInvalidateRange((void*)(CACHED + PODRACE_BASE), PODRACE_CODE_SIZE);

	say(BLACK, "Run %u   %s   %u MiB free", (unsigned)run, stamp, (unsigned)free_mb);
	say(BLACK, " ");
	say(BLACK, "Stop: hold L+R+Z+Down until the top-left bar fills.");
	say(BLACK, "Yellow = saving   Green = safe to power off   Red = SD error");
	say(BLACK, "Leave the SD card in during play.");
	say(BLACK, " ");
	say(BLACK, "Starting the game...");
	sleep(4);
}
