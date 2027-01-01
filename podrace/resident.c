// SPDX-License-Identifier: GPL-2.0-or-later
// The recorder that runs inside LEGO Star Wars (GL5E4F revision 0), from Podrace's podrace.dol
// (Tools/podrace/dol/resident.c). What it records is the same. It differs in where it lives and in how
// a block leaves: the kernel takes finished blocks out of shared memory and writes them to the SD
// card, so nothing here touches a card.
#include <stdbool.h>
#include "shared.h"
typedef uint32_t u32;
typedef uint8_t u8;
#define MEM(a) (*(volatile u32*)(a))
#define CACHED 0x80000000u
#define UNCACHED 0xc0000000u
#define SETUP ((const volatile PodraceSetup*)(UNCACHED + PODRACE_SETUP))
#define STATE ((PodraceState*)(CACHED + PODRACE_STATE))
#define LINK ((const volatile PodraceLink*)(UNCACHED + PODRACE_LINK))
#define RING ((Block*)(CACHED + PODRACE_RING))
// The game's functions. They are out of reach of a plain call from here.
#define PADRead ((u32 (*)(volatile u8*))0x8016ee88)
#define read_pads ((void (*)(void))0x800340e0)
// The game's small data, which it keeps r13 at. Only for code the game calls, not for its start.
register u8* sda asm("r13");
#define SDA(a) (*(volatile u32*)(sda + (int)((a) - 0x8040fa40u)))

static inline u32 time_base(void)
{
  u32 t;
  asm volatile("mftb %0" : "=r"(t));
  return t;
}

// The time in the GameCube's ticks, which wraps where a GameCube's would.
static u32 ticks(void)
{
  u32 high, low, again;
  do
  {
    asm volatile("mftbu %0" : "=r"(high));
    low = time_base();
    asm volatile("mftbu %0" : "=r"(again));
  } while (high != again);
  return (u32)WII_TICKS((uint64_t)high << 32 | low);
}

// The kernel reads memory, not this processor's cache.
static void flush(const void* start, u32 size)
{
  for (u32 i = 0; i < size; i += 32)
    asm volatile("dcbst 0,%0" : : "r"((u32)start + i) : "memory");
  asm volatile("sync" ::: "memory");
}

static void publish(PodraceState* s)
{
  flush(s, sizeof(*s));
}

static u8 raw[2][12];
static volatile u32 pushed[2];
__attribute__((noinline)) static void draw_status(PodraceState* s)
{
  u32 err = s->error, stopped = s->stopped, held = s->held;
  if (!(held | stopped | err))
    return;
  // The game draws over the bar every frame, so it flickers. After an error, show it for ten seconds and
  // then only while the stop buttons are held.
  if (err)
  {
    if (held >= 600 && (raw[0][1] & 0x74) != 0x74)
      return;
    s->held = held + 1;
  }
  u32 wpl = (*(volatile uint16_t*)0xcc002048 >> 8) & 0x7f;
  if (wpl - 20u > 28u)
    return;
  u32 stride = wpl * 8;
  u32 fill = stopped || err ? 90 : held;
  u32 color = err ? 0x515a51f0u : (stopped && LINK->saved == s->produced ? 0x91369122u : 0xd210d292u);
  u32 reg = MEM(0xcc00201c);
  u32 phys = (reg & 0x10000000u) ? ((reg & 0xffffffu) << 5) : (reg & 0x01ffffe0u);
  if (phys - 0x3100u > 0x01600000u)
    return;
  // The game has one framebuffer.
  volatile u32* fb = (volatile u32*)(0xc0000000u | phys) + 40 * stride + 24;
  for (u32 y = 0; y < 16; y++, fb += stride)
  {
    u32 top = !y || y == 15;
    fb[0] = fb[91] = 0xeb80eb80u;
    for (u32 x = 1; x <= 90; x++)
      fb[x] = top ? 0xeb80eb80u : (x <= fill ? color : 0x10801080u);
    if (err && y - 4u < 8u)
      for (u32 t = 0; t < err; t++)
        fb[3 + t * 8] = 0xeb80eb80u;
  }
}

static void commit(PodraceState* s, Block* b)
{
  b->length = s->frame - b->first;
  b->crc = block_crc(b);
  flush(b, sizeof(*b));
  ++s->produced;
  publish(s);
}

u32 pad_read(volatile u8* pads)
{
  u32 result = PADRead(pads);
  for (int i = 0; i < 24; i++)
    ((u8*)raw)[i] = pads[i];
  return result;
}

// DVDLowRead has saved LR and still has the request size in r4 and byte offset in r5. r8 and r9 are
// volatile scratch. Replay the displaced mr-equivalent without altering CR.
// No DI access, waits, calls or journal writes in the SDK's read path.
extern void count_read(void);
volatile u32 dvd_totals[3];
static u8 timing;
asm(".global count_read\ncount_read:\n"
    "lis 8,dvd_totals@ha\n lwz 9,dvd_totals@l(8)\n addi 9,9,1\n stw 9,dvd_totals@l(8)\n"
    "lwz 9,dvd_totals+4@l(8)\n add 9,9,4\n stw 9,dvd_totals+4@l(8)\n"
    "stw 5,dvd_totals+8@l(8)\n addi 25,4,0\n blr");

static Step last;
static u32 used;
static void record(PodraceState* s, u32 rng)
{
  u32 queued = SDA(0x80408e80);
  u32 busy = queued != 0;
  u32 job = (SDA(0x80408e7c) - queued) & 15;
  u32 retraces = SDA(0x8040a3f0);
  u32 lag = SDA(0x80408fb0);
  u32 load = busy | ((SDA(0x804093e4) != 0) << 1) | (job << 2) | ((lag > 2 ? 2 : lag) << 6);
  // The kernel leaves the SD card alone while the game loads, if there is room to wait.
  if (s->busy != busy)
  {
    s->busy = busy;
    publish(s);
  }
  if (s->error || s->stopped)
    return;
  u32 failed = LINK->error;
  if (failed || s->produced - LINK->saved >= PODRACE_BLOCKS || s->produced >= s->limit)
  {
    s->error = failed ? failed : PODRACE_ERROR_FULL;
    publish(s);
    return;
  }
  Block* b = RING + s->produced % PODRACE_BLOCKS;
  u32 level = SDA(0x804093ac), target = SDA(0x804093b0);
  u8 music = *(volatile u8*)0x803e02a1;
  if (b->seq != s->produced || b->magic != DATA)
  {
    b->magic = DATA;
    b->seq = s->produced;
    b->run = s->run;
    b->first = s->frame;
    b->count = 0;
    used = 0;
    b->flags = 2 | NO_MOVIE;
    b->boot = s->boot;
    b->level = level;
    b->timing = timing;
    b->snapshots = 0;
    b->busy = busy;
    b->music = music;
    b->rng = rng;
    b->random = SDA(0x80407b48);
    b->seed = SDA(0x80409134);
    b->cost = s->cost;
    for (int i = 0; i < 2; i++)
    {
      u32 obj = MEM(0x801d5338 + 4 * i);
      b->positions[i] = 0;
      b->hearts[i] = 255;
      if (obj - 0x80003100u <= 0x017fbf00u && !(obj & 3))
      {
        b->positions[i] = MEM(obj + 0x6c) ^ MEM(obj + 0x70) ^ MEM(obj + 0x74);
        u32 owner = MEM(obj + 0xeec);
        if (owner - 0x80003100u <= 0x017fc700u && !(owner & 3))
          b->hearts[i] = *(volatile u8*)(owner + 0x7d7);
      }
    }
  }
  Step next;
  Step* f = &next;
  f->level = level;
  f->target = target;
  f->load = load;
  // While the game goes on, the loader adds a model's texture animations, then the model of a
  // streamed character, and only then reports the job done.
  int streaming = SDA(0x8040907c);
  u32 published = 0;
  u32 models = SDA(0x80408df0);
  if ((u32)streaming < 256 && models - 0x80003100u <= 0x017fcee0u && !(models & 3))
  {
    u32 table = MEM(models + 28);
    if (table - 0x80003100u <= 0x017fcd00u && !(table & 1))
      published = ((volatile int16_t*)table)[streaming] != -1;
  }
  u32 animations = SDA(0x80407bf4) >> 4;
  f->animations[0] = animations >> 8;
  f->animations[1] = animations;
  f->card = SDA(0x8040a434);
  for (int i = 0; i < 8; i++)
    f->pushes[i] = ((volatile u8*)pushed)[i];
  // Two threads show loading screens, so the count jumps about there and means nothing.
  if (busy || retraces > 3)
    retraces = busy ? 1 : 3;
  f->music = (music != 0) | (retraces << 1) | (published << 3) | ((SDA(0x804080f8) & 7) << 4) |
             ((SDA(0x8040a770) != 0) << 7);
  for (int p = 0; p < 2; p++)
  {
    const u8* pad = raw[p];
    for (int j = 0; j < 8; j++)
      f->pads[p][j] = pad[10] ? 0 : pad[j];
    if (pad[10])
      f->pads[p][0] = 0x80;
    else
    {
      f->pads[p][0] &= 0x1f;
      f->pads[p][1] &= 0x7f;
    }
  }
  if (!(MEM(0xcc003000) & 0x10000))
    f->pads[0][0] |= 0x40;
  ++s->frame;
  s->held = (f->pads[0][1] & 0x74) == 0x74 ? s->held + 1 : 0;
  if (s->held >= 90)
  {
    s->stopped = 1;
    b->flags |= 1;
  }
  // A held pad costs nothing until the heartbeat, even on a long loading screen.
  u32 mask = b->count ? 0 : TICK;
  for (u32 i = 0; i < sizeof(Step); i++)
    if (!b->count || ((u8*)f)[i] != ((u8*)&last)[i])
    {
      mask |= 1u << i;
      // Pads need no time of their own.
      if (i < 4 || (i >= 20 && i < 23))
        mask |= TICK;
    }
  if (mask)
  {
    u8* out = b->events + used;
    u32 tick = ticks();
    if ((mask & 2) || ((load ^ last.load) & 3))
    {
      u32* totals = b->totals + PAYLOAD / 4 - 3 * ++b->snapshots;
      totals[0] = dvd_totals[0];
      totals[1] = dvd_totals[1];
      totals[2] = dvd_totals[2];
    }
    *out++ = s->frame - 1 - b->first;
    for (int i = 24; i >= 0; i -= 8)
      *out++ = mask >> i;
    if (mask & TICK)
      for (int i = 24; i >= 0; i -= 8)
        *out++ = tick >> i;
    for (u32 i = 0; i < sizeof(Step); i++)
      if (mask >> i & 1)
        *out++ = ((u8*)f)[i];
    used = out - b->events;
    ++b->count;
    last = next;
  }
  u32 steps = s->frame - b->first;
  if (used + 12 * b->snapshots > PAYLOAD - EVENT - 12 || (!busy && steps >= 90) || steps >= STEPS ||
      s->stopped)
    commit(s, b);
}

void hook(void)
{
  // Showing the frame can draw a random number, and playback looks before that.
  u32 rng = SDA(0x80407b40);
  read_pads();
  u32 start = time_base();
  PodraceState* s = STATE;
  record(s, rng);
  u32 elapsed = WII_TICKS(time_base() - start);
  if (elapsed > s->cost)
    s->cost = elapsed;
  draw_status(s);
}

// The game pushes apart characters that overlap, and reads which of them may move from a list on the
// stack that it never fills in. So what an interrupt left there decides. Note which of the r4 words
// are not zero. The caller has saved LR and needs only r1, r4 and r9 kept, and the list in r6.
extern void pushes(void);
asm(".text\n.global pushes\npushes:\n"
    "lwz 6,1072(1)\n cmpwi 4,0\n blelr\n mtctr 4\n slwi 10,4,2\n add 10,10,6\n"
    "li 7,0\n li 8,0\n"
    "1: lwzu 0,-4(10)\n addic 0,0,-1\n adde 7,7,7\n adde 8,8,8\n bdnz 1b\n"
    "lis 10,pushed@ha\n stw 8,pushed@l(10)\n stw 7,pushed+4@l(10)\n blr");

// A word of the game to change, if it is what the disc has there. A hook takes the word's place with
// a call to the jump the kernel made for it, and r0 and CTR are free at each of those.
typedef struct
{
  u32 addr, original, word;
} Patch;
enum
{
  CALL = 0x48000001,  // bl, to the hook whose number is in the low bits
  HOOK_PAD_READ = 0,
  HOOK_FRAME,
  HOOK_PUSHES,
  HOOK_COUNT_READ
};
static const Patch patches[] = {
    {0x800341b0, 0x4813acd9, CALL | HOOK_PAD_READ << 2},
    {0x80025c0c, 0x4800e4d5, CALL | HOOK_FRAME << 2},
    {0x80129c48, 0x80c10430, CALL | HOOK_PUSHES << 2},
    {0x80129c68, 0x80c10430, CALL | HOOK_PUSHES << 2},
    // The title screen's movie returns at once (blr), as in Podrace's own patches.
    {0x8010ca18, 0x9421ffc0, 0x4e800020},
    // The SDK's default sampling rate for controllers on NTSC: every 246 lines, twice a field. The game
    // reads them once a frame, as late as its drawing makes it, so what it gets can be most of a frame
    // old. Use the SDK's own 1 ms rate instead, every 14 lines and 19 times. No interrupts come with it.
    {0x801f5b40, 0x00f60200, 0x000e1300},
    {0x8016b5fc, 0x3b240000, CALL | HOOK_COUNT_READ << 2},  // Last, for its result
};

// Podrace's V-sync move (Data/Sys/Orca/GL5E4F.patches there, and LSW1.md, "Input latency"). The game
// waits for the screen's retrace before it copies a finished frame to the picture the screen shows.
// With this it copies at once and waits afterwards, and only if no retrace has passed since its last
// wait, so a frame that runs late is not held back. A press shows up to a frame sooner. On a real
// screen the copy lands in the middle of a picture being shown, which can tear. All or none of it.
static const Patch early_copy[] = {
    {0x80036dec, 0x800d855c, 0x48000028},  // Skip the old wait
    {0x80036df0, 0x2c000000, 0x7c09f800},  // wait: cmpw r9, r31 (no retrace since the last wait?)
    {0x80036df4, 0x4182001c, 0x800d855c},
    {0x80036df8, 0x812da9a8, 0x2c800000},
    {0x80036dfc, 0x800da9ac, 0x4c461382},
    {0x80036e00, 0x7c090000, 0x912d8524},
    {0x80036e04, 0x40820010, 0x4c820020},  // bnelr: late, so no wait
    {0x80036e08, 0x48135b11, 0x39290001},
    {0x80036e0c, 0x48000008, 0x912d8524},
    {0x80036e10, 0x48135b09, 0x48135b08},  // b VIWaitForRetrace
    {0x80036e14, 0x38600001, 0x38600001},
    {0x80036fe8, 0x816d8524, 0x83ed8524},
    {0x80036ff8, 0x2c0b0000, 0x4bfffdf9},  // bl wait
    {0x80036ffc, 0x40820018, 0x2c1f0000},
    {0x80037000, 0x3c608003, 0x40820014},
    {0x80037004, 0x386372f0, 0x3c608003},
    {0x80037008, 0x48148c19, 0x386372f0},
    {0x8003700c, 0x38000001, 0x48148c15},  // bl GXSetDrawSyncCallback
    {0x80037010, 0x900d8524, 0x60000000},
    {0x80037014, 0x80010014, 0x80010014},
    {0x80037024, 0x4e800020, 0x4e800020},
};
#define EARLY_COPY_DONE 0x80u  // Its bit in PodraceState's patched

static bool patch(const Patch* p, u32 stubs)
{
  u32 addr = p->addr;
  if (MEM(addr) != p->original)
    return false;
  u32 word = p->word;
  if ((word & 0xfc000003) == CALL)
    word = CALL | ((stubs + (word & 0x3fc) * 4 - addr) & 0x03fffffc);
  MEM(addr) = word;
  asm volatile("dcbst 0,%0; sync; icbi 0,%0; sync; isync" : : "r"(addr) : "memory");
  return true;
}

// The kernel sends the game's start here, every time the game starts, once Nintendont has made its
// own changes to the game. Returns where the game really starts.
u32 boot(void)
{
  PodraceState* s = STATE;
  if (s->booted)
  {
    // A reset can come in the middle of a block.
    if (s->produced - LINK->saved < PODRACE_BLOCKS && !s->error)
    {
      Block* b = RING + s->produced % PODRACE_BLOCKS;
      if (b->magic == DATA && b->seq == s->produced)
        commit(s, b);
    }
    ++s->boot;
  }
  else
  {
    pushed[0] = pushed[1] = 0;
    s->booted = 1;
  }
  u32 stubs = LINK->stubs, done = 0;
  for (u32 i = 0; i < sizeof(patches) / sizeof(patches[0]); i++)
  {
    timing = patch(&patches[i], stubs);
    done |= (u32)timing << i;
  }
  if (SETUP->options & PODRACE_EARLY_COPY)
  {
    const u32 count = sizeof(early_copy) / sizeof(early_copy[0]);
    u32 same = 0;
    for (u32 i = 0; i < count; i++)
      same += MEM(early_copy[i].addr) == early_copy[i].original;
    if (same == count)
    {
      for (u32 i = 0; i < count; i++)
        patch(&early_copy[i], stubs);
      done |= EARLY_COPY_DONE;
    }
  }
  s->patched = done;
  publish(s);
  return LINK->entry;
}

extern void start(void);
asm(".text\n.global start\nstart:\n"
    "lis 1,0x9290\n ori 1,1,0x3ff0\n li 0,0\n stw 0,0(1)\n"
    "bl boot\n mtctr 3\n bctr");

__attribute__((section(".header"), used)) static const PodraceCode code = {
    PODRACE_MAGIC, (u32)start, {(u32)pad_read, (u32)hook, (u32)pushes, (u32)count_read}};
