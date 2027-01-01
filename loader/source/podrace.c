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
#include <strings.h>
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
#include "podrace_codes_bin.h"
#include "shared.h"

#define ROOT "sd:/podrace/replays"
#define CACHED 0x80000000u

extern u32 __SYS_GetRTC(u32 *gctime);
extern FATFS *devices[2];
extern u32 Shutdown;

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
		"Podrace for Wii %u  -  experimental console recording", PODRACE_VERSION);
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

/** What the player chooses before the game starts: Gecko codes, and how the app itself runs. **/
#define MAX_CODES 32
#define MAX_WORDS 4096
// What the game has room for below its own code, less the jumps the kernel puts there after the
// codes (kernel/Patch.c, "Possible Code Size").
#define GCT_LIMIT 4096
#define FOLDER "sd:/podrace"
#define SETTINGS FOLDER "/wii.ini"
#define OWN_CODES FOLDER "/codes.ini"
#define GCT "/podrace/wii.gct"

typedef struct
{
	char name[40], creator[24], note[72];
	u16 first, words; // In code_words
	bool on, bad;
} Code;
static Code codes[MAX_CODES];
static u32 code_words[MAX_WORDS];
static int code_count, word_count;
static bool own_codes;
static bool log_on;
// A setting named "log" is from version 5 or before, where the log was on by default. It is ignored.
#define LOG_SETTING "troubleshooting-log="
// The load test: the game plays itself through every level load, with reads held back by a different
// share in each pass (kernel/Podrace.c). The usual shares come first, last and in the middle, which
// shows how much a load moves by itself. The others change one at a time, and the last two go further.
static const struct { const char *name, *note; u8 passes; } tests[] = {
	{"off", "Off: play as usual.", 0},
	{"one pass, about 15 minutes", "Plays every level load by itself, then turns the Wii off. Needs no controller.", 1},
	{"ten passes, under 3 hours", "The same ten times, to measure loads with other settings. Turns the Wii off.", 10}
};
static const u8 test_shares[10][2] = {
	{50, 10}, {50, 0}, {30, 10}, {50, 25}, {50, 10}, {70, 10}, {0, 0}, {50, 50}, {30, 25}, {50, 10}};
// Not kept for the next time, so that nobody gets a test when they meant to play.
static int test;
// For the recording: a codes.ini with only the codes that are on, as Podrace writes one for a run.
static char *codes_text;
static u32 codes_bytes;

static char *trimmed(char *s)
{
	char *end;
	while (*s == ' ' || *s == '\t' || *s == '\r')
		s++;
	end = s + strlen(s);
	while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
		*--end = 0;
	return s;
}

static bool hex_word(const char *s, u32 *out)
{
	u32 value = 0;
	int i;
	for (i = 0; i < 8; i++)
	{
		char c = s[i];
		u32 digit;
		if (c >= '0' && c <= '9')
			digit = c - '0';
		else if (c >= 'a' && c <= 'f')
			digit = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			digit = c - 'A' + 10;
		else
			return false;
		value = value << 4 | digit;
	}
	*out = value;
	return true;
}

static void copy_text(char *to, size_t size, const char *from)
{
	strncpy(to, from, size - 1);
	to[size - 1] = 0;
}

// A codes.ini as Dolphin and Podrace keep one (Launcher/podrace/src/codes.rs, parse). Every code
// starts off.
static void parse_codes(const char *text, u32 size)
{
	Code *code = NULL;
	bool sections = false, gecko;
	u32 at = 0, i;

	code_count = word_count = 0;
	for (i = 0; i < size; i++)
		if (text[i] == '[' && (i == 0 || text[i - 1] == '\n'))
			sections = true;
	gecko = !sections;
	while (at < size)
	{
		char buffer[160], *line, *open, *close;
		u32 length = 0;
		while (at < size && text[at] != '\n')
		{
			if (length < sizeof(buffer) - 1)
				buffer[length++] = text[at];
			at++;
		}
		at++;
		buffer[length] = 0;
		line = trimmed(buffer);
		if (!line[0] || line[0] == '#')
			continue;
		if (line[0] == '[')
		{
			gecko = !strcasecmp(line, "[Gecko]");
			code = NULL;
			continue;
		}
		if (!gecko)
			continue;
		if (line[0] == '$')
		{
			code = NULL;
			if (code_count == MAX_CODES)
				continue;
			code = &codes[code_count++];
			memset(code, 0, sizeof(*code));
			code->first = word_count;
			open = strchr(line, '[');
			if (open)
			{
				*open++ = 0;
				close = strchr(open, ']');
				if (close)
					*close = 0;
				copy_text(code->creator, sizeof(code->creator), trimmed(open));
			}
			// A longer name would not be the same code's in the recording.
			if (strlen(trimmed(line + 1)) >= sizeof(code->name))
				code->bad = true;
			copy_text(code->name, sizeof(code->name), trimmed(line + 1));
		}
		else if (!code)
			continue;
		else if (line[0] == '*')
		{
			if (!code->note[0])
				copy_text(code->note, sizeof(code->note), trimmed(line + 1));
		}
		else
		{
			u32 a, b;
			if (strlen(line) != 17 || line[8] != ' ' || !hex_word(line, &a) || !hex_word(line + 9, &b) ||
				word_count + 2 > MAX_WORDS)
			{
				code->bad = true;
				continue;
			}
			code_words[word_count++] = a;
			code_words[word_count++] = b;
			code->words += 2;
		}
	}
	for (i = 0; i < (u32)code_count; i++)
		if (!codes[i].words || !codes[i].name[0])
			codes[i].bad = true;
}

// A whole small file from the SD card, with a 0 after it. NULL if it is not there.
static char *read_file(const char *path, u32 most, u32 *size)
{
	FIL file;
	UINT got = 0;
	char *text;

	if (f_open_char(&file, path, FA_READ | FA_OPEN_EXISTING) != FR_OK)
		return NULL;
	*size = f_size(&file) > most ? most : (u32)f_size(&file);
	text = (char*)malloc(*size + 1);
	if (text && f_read(&file, text, *size, &got) != FR_OK)
		got = 0;
	f_close(&file);
	if (!text)
		return NULL;
	*size = got;
	text[got] = 0;
	return text;
}

static bool write_file(const char *path, const void *data, u32 size)
{
	FIL file;
	UINT wrote = 0;
	bool ok;

	if (f_open_char(&file, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
		return false;
	ok = f_write(&file, data, size, &wrote) == FR_OK && wrote == size;
	return f_close(&file) == FR_OK && ok;
}

static u32 gct_bytes(void)
{
	u32 bytes = 16;
	int i;
	for (i = 0; i < code_count; i++)
		if (codes[i].on)
			bytes += codes[i].words * 4u;
	return bytes;
}

static void settings_text(char *out, size_t size)
{
	int i, at;
	at = snprintf(out, size, "# Podrace for Wii: what its menu was left at.\n" LOG_SETTING "%d\n", log_on);
	for (i = 0; i < code_count && at < (int)size; i++)
		if (codes[i].on)
			at += snprintf(out + at, size - at, "code=%s\n", codes[i].name);
}

static void load_settings(void)
{
	u32 size, at = 0;
	char *text = read_file(SETTINGS, 4096, &size);
	int i;

	if (!text)
		return;
	while (at < size)
	{
		char *line = text + at, *end = strchr(line, '\n');
		at = end ? (u32)(end - text) + 1 : size;
		if (end)
			*end = 0;
		line = trimmed(line);
		if (!strncmp(line, LOG_SETTING, strlen(LOG_SETTING)))
			log_on = line[strlen(LOG_SETTING)] != '0';
		else if (!strncmp(line, "code=", 5))
			for (i = 0; i < code_count; i++)
				if (!codes[i].bad && !strcmp(codes[i].name, line + 5) && gct_bytes() + codes[i].words * 4u <= GCT_LIMIT)
					codes[i].on = true;
	}
	free(text);
}

// The codes that are on, for the game (a .gct file, which the kernel loads) and for the recording.
// False if the file can't be written.
static bool use_codes(void)
{
	u32 *gct, bytes = gct_bytes(), at = 0, size = 64;
	int i, j;
	bool ok;

	ncfg->Config &= ~(NIN_CFG_CHEATS | NIN_CFG_CHEAT_PATH);
	if (bytes == 16)
		return true;
	gct = (u32*)malloc(bytes);
	for (i = 0; i < code_count; i++)
		if (codes[i].on)
			size += 96 + codes[i].words * 9u + sizeof(codes[i].name);
	codes_text = (char*)malloc(size);
	if (!gct || !codes_text)
		return false;
	gct[at++] = 0x00d0c0de;
	gct[at++] = 0x00d0c0de;
	codes_bytes = snprintf(codes_text, size, "[Gecko]\n");
	for (i = 0; i < code_count; i++)
	{
		const Code *code = &codes[i];
		if (!code->on)
			continue;
		codes_bytes += snprintf(codes_text + codes_bytes, size - codes_bytes, code->creator[0] ? "$%s [%s]\n" : "$%s\n",
			code->name, code->creator);
		for (j = 0; j < code->words; j += 2)
		{
			gct[at++] = code_words[code->first + j];
			gct[at++] = code_words[code->first + j + 1];
			codes_bytes += snprintf(codes_text + codes_bytes, size - codes_bytes, "%08X %08X\n",
				(unsigned)code_words[code->first + j], (unsigned)code_words[code->first + j + 1]);
		}
	}
	codes_bytes += snprintf(codes_text + codes_bytes, size - codes_bytes, "[Gecko_Enabled]\n");
	for (i = 0; i < code_count; i++)
		if (codes[i].on)
			codes_bytes += snprintf(codes_text + codes_bytes, size - codes_bytes, "$%s\n", codes[i].name);
	gct[at++] = 0xf0000000;
	gct[at++] = 0;
	ok = write_file("sd:" GCT, gct, bytes);
	free(gct);
	if (!ok)
		return false;
	ncfg->Config |= NIN_CFG_CHEATS | NIN_CFG_CHEAT_PATH;
	strcpy(ncfg->CheatPath, GCT);
	return true;
}

static void draw_menu(int at, const char *said)
{
	int i, y = MENU_POS_Y + 20 * 2, on = 0;
	const char *note = "";

	for (i = 0; i < code_count; i++)
		on += codes[i].on;
	ClearScreen();
	PrintFormat(DEFAULT_SIZE, BLACK, MENU_POS_X, MENU_POS_Y,
		"Podrace for Wii %u  -  experimental console recording", PODRACE_VERSION);
	PrintFormat(DEFAULT_SIZE, at == 0 ? BLUE : BLACK, MENU_POS_X, y, "%s Start the game", at == 0 ? ">" : " ");
	y += 30;
	PrintFormat(DEFAULT_SIZE, GRAY, MENU_POS_X, y, "  Codes%s. They change the game; a recording says which were on.",
		own_codes ? " from podrace/codes.ini" : "");
	y += 20;
	for (i = 0; i < code_count; i++, y += 20)
	{
		const Code *code = &codes[i];
		bool here = at == 1 + i;
		PrintFormat(DEFAULT_SIZE, here ? BLUE : code->bad ? GRAY : BLACK, MENU_POS_X, y, "%s [%s] %s", here ? ">" : " ",
			code->bad ? "?" : code->on ? "x" : " ", code->name);
		if (here)
			note = code->bad ? "This code can't be read." : code->note;
	}
	if (!code_count)
	{
		PrintFormat(DEFAULT_SIZE, GRAY, MENU_POS_X, y, "    None.");
		y += 20;
	}
	y += 10;
	PrintFormat(DEFAULT_SIZE, GRAY, MENU_POS_X, y, "  Settings");
	y += 20;
	PrintFormat(DEFAULT_SIZE, at == 1 + code_count ? BLUE : BLACK, MENU_POS_X, y, "%s Log for troubleshooting: %s",
		at == 1 + code_count ? ">" : " ", log_on ? "on" : "off");
	if (at == 1 + code_count)
		note = "ndebug.log on the SD card. The game starts and resets a little slower with it.";
	y += 20;
	PrintFormat(DEFAULT_SIZE, at == 2 + code_count ? BLUE : BLACK, MENU_POS_X, y, "%s Load test: %s",
		at == 2 + code_count ? ">" : " ", tests[test].name);
	if (at == 2 + code_count)
		note = tests[test].note;
	y += 30;
	PrintFormat(DEFAULT_SIZE, said ? MAROON : GRAY, MENU_POS_X, y, "%s", said ? said : note);
	y += 30;
	PrintFormat(DEFAULT_SIZE, BLACK, MENU_POS_X, y, "Up/Down: choose   A: change   Start: start the game   B: leave");
	if (on)
	{
		y += 20;
		PrintFormat(DEFAULT_SIZE, BLACK, MENU_POS_X, y, "%d code%s on, %u of %u bytes.", on, on == 1 ? "" : "s",
			(unsigned)gct_bytes(), GCT_LIMIT);
	}
	GRRLIB_Render();
	ClearScreen();
}

const char *PodraceTestCard(void)
{
	return "sd:" PODRACE_TEST_CARD;
}

void PodraceMenu(void)
{
	char before[4096], after[4096];
	u32 size = 0;
	char *own;
	int at = 0, rows, i;
	bool redraw = true, start = false;
	const char *said = NULL;

	if (!devices[DEV_SD])
		return; // PodracePrepare says so.
	f_mkdir_char(FOLDER);
	own = read_file(OWN_CODES, 256 << 10, &size);
	own_codes = own != NULL;
	if (own)
		parse_codes(own, size);
	else
		parse_codes((const char*)podrace_codes_bin, podrace_codes_bin_size);
	free(own);
	load_settings();
	settings_text(before, sizeof(before));
	rows = 3 + code_count;

	// The button that started the app is still down.
	for (i = 0; i < 120; i++)
	{
		VIDEO_WaitVSync();
		FPAD_Update();
		if (i >= 10 && !FPAD_OK(true) && !FPAD_Start(true) && !FPAD_Cancel(true))
			break;
		if (i == 0)
			draw_menu(at, NULL);
	}
	while (!start)
	{
		bool ok, begin, leave, up, down;
		VIDEO_WaitVSync();
		FPAD_Update();
		if (Shutdown)
			LoaderShutdown();
		begin = FPAD_Start(false);
		ok = !begin && FPAD_OK(false);
		leave = !begin && !ok && FPAD_Cancel(false);
		down = !begin && !ok && !leave && FPAD_Down(false);
		up = !begin && !ok && !leave && !down && FPAD_Up(false);
		if (begin || (ok && at == 0))
			start = true;
		else if (leave)
			ExitToLoader(0);
		else if (ok && at <= code_count)
		{
			Code *code = &codes[at - 1];
			said = NULL;
			if (code->bad)
				said = "This code can't be read, so it stays off.";
			else if (!code->on && gct_bytes() + code->words * 4u > GCT_LIMIT)
				said = "The game has no room for this code with the others that are on.";
			else
				code->on = !code->on;
		}
		else if (ok && at == 1 + code_count)
			log_on = !log_on;
		else if (ok)
			test = (test + 1) % (sizeof(tests) / sizeof(tests[0]));
		else if (down)
			at = (at + 1) % rows;
		else if (up)
			at = (at + rows - 1) % rows;
		if (ok || up || down)
			redraw = true;
		if (up || down)
			said = NULL;
		if (redraw)
			draw_menu(at, said);
		redraw = false;
	}

	settings_text(after, sizeof(after));
	if (strcmp(before, after) && !write_file(SETTINGS, after, strlen(after)))
		PodraceRefuse("Can't keep the menu's choices on the SD card. Is it locked?");
	if (test)
	{
		static const WCHAR card[] = {'s', 'd', ':', '/', 'p', 'o', 'd', 'r', 'a', 'c', 'e', '/',
			'l', 'o', 'a', 'd', 't', 'e', 's', 't', '.', 'r', 'a', 'w', 0}; // PODRACE_TEST_CARD
		FRESULT res = f_unlink(card);
		if (res != FR_OK && res != FR_NO_FILE)
			PodraceRefuse("Can't make the load test's memory card on the SD card. Is it locked?");
		// The log has what the loads are made of, and no codes: they change what the game does.
		ncfg->Config |= NIN_CFG_MEMCARDEMU;
		log_on = true;
		for (i = 0; i < code_count; i++)
			codes[i].on = false;
	}
	if (log_on)
		ncfg->Config |= NIN_CFG_LOG;
	else
		ncfg->Config &= ~NIN_CFG_LOG;
	if (!use_codes())
		PodraceRefuse("Can't write the codes to the SD card. Is it locked?");
	FlushDevices();
	count = 0;
	show();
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
	u16 card_mbits = 0, save_sectors = 0, code_sectors = (u16)((codes_bytes + 511u) / 512u);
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

	// The load test starts on a blank card of its own and leaves the one in slot A alone.
	if (test)
		card_mbits = 16;
	else
		read_slot_a_saves(&card_mbits, &saves, &save_bytes, &save_sectors);

	++run;
	snprintf(path, sizeof(path), "%s/%s_%06u.podrace", month, stamp, (unsigned)run);
	first = 1 + save_sectors + code_sectors;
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
			sector->recorder = PODRACE_VERSION;
			sector->code_sectors = code_sectors;
			sector->code_bytes = codes_bytes;
			if (test)
			{
				sector->card_flags |= LOAD_TEST;
				sector->test_starts = tests[test].passes * TEST_PARTS;
				memcpy(sector->test_shares, test_shares, tests[test].passes * 2);
			}
		}
		else if (i <= save_sectors)
		{
			u32 off = (i - 1) * 512u;
			u32 left = off < save_bytes ? save_bytes - off : 0;
			memcpy(sector, saves + off, left > 512u ? 512u : left);
		}
		else
		{
			u32 off = (i - 1 - save_sectors) * 512u;
			u32 left = off < codes_bytes ? codes_bytes - off : 0;
			memcpy(sector, codes_text + off, left > 512u ? 512u : left);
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
	setup->test_starts = tests[test].passes * TEST_PARTS;
	memcpy(setup->test_shares, test_shares, tests[test].passes * 2);
	strncpy(setup->path, path + 3, sizeof(setup->path) - 1);  // From the card's root, for the kernel
	state->run = run;
	state->started = (u32)now;
	state->limit = SECTORS - first;
	DCFlushRange((void*)(CACHED + PODRACE_BASE), PODRACE_END - PODRACE_BASE);
	ICInvalidateRange((void*)(CACHED + PODRACE_BASE), PODRACE_CODE_SIZE);

	say(BLACK, "Run %u   %s   %u MiB free", (unsigned)run, stamp, (unsigned)free_mb);
	say(BLACK, " ");
	if (test)
	{
		say(BLACK, "Load test, %s. No codes, and a blank memory card of its own.", tests[test].name);
		say(BLACK, "Leave the Wii alone until it turns itself off. The TV can be off.");
		say(BLACK, "To end it early, hold L+R+Z+Down on controller 1 for two seconds.");
	}
	else
		say(BLACK, "Stop: hold L+R+Z+Down until the top-left bar fills.");
	say(BLACK, "Yellow = saving   Green = safe to power off   Red = SD error");
	say(BLACK, "Leave the SD card in during play.");
	say(BLACK, " ");
	say(BLACK, "Starting the game...");
	sleep(test ? 8 : 4);
}
