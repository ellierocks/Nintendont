// SPDX-License-Identifier: GPL-2.0-or-later
// The Wii's PowerPC, for recording.py: starts the recorder the way the kernel has it started and then
// calls it once a frame, with nothing of the game around it but the memory it looks at. A Linux program
// for qemu-ppc, with no C library.
#include "../shared.h"
typedef uint32_t u32;
typedef uint8_t u8;
#define MEM(a) (*(volatile u32*)(a))
#define CODE ((const PodraceCode*)(0x80000000u | PODRACE_BASE))
#define FRAMEBUFFER 0x00500000u
enum
{
  EXIT = 1,
  READ = 3,
  WRITE = 4,
  MMAP = 90,
  SHARED = 0x11,    // MAP_SHARED | MAP_FIXED
  ANONYMOUS = 0x32  // MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS
};

static u32 sys(u32 number, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f)
{
  register u32 r0 asm("r0") = number;
  register u32 r3 asm("r3") = a;
  register u32 r4 asm("r4") = b;
  register u32 r5 asm("r5") = c;
  register u32 r6 asm("r6") = d;
  register u32 r7 asm("r7") = e;
  register u32 r8 asm("r8") = f;
  asm volatile("sc" : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7), "+r"(r8)
               : : "r9", "r10", "r11", "r12", "cr0", "ctr", "memory");
  return r3;
}

static void map(u32 address, u32 size, u32 how, u32 file)
{
  if (sys(MMAP, address, size, 7, how, file, 0) != address)
    sys(EXIT, 2, 0, 0, 0, 0, 0);
}

// The first two bytes in are the files of the memory both processors share and of the SD card. Returns
// where the recorder starts.
u32 set_up(void)
{
  extern void game_start(void);
  u8 files[2];
  sys(READ, 0, (u32)files, 2, 0, 0, 0);
  map(0x80000000u, 24 << 20, ANONYMOUS, -1);
  map(0xc0000000u, 24 << 20, ANONYMOUS, -1);
  map(0xcc002000u, 0x2000, ANONYMOUS, -1);
  map(0x80000000u | PODRACE_BASE, 0x10000, SHARED, files[0]);
  map(0xc0000000u | PODRACE_BASE, 0x10000, SHARED, files[0]);
  // The game's start, where the recorder goes on to, and the two functions it calls.
  MEM(0x80003100u) = 0x3c600000u | (u32)game_start >> 16;      // lis r3
  MEM(0x80003104u) = 0x60630000u | ((u32)game_start & 0xffff);  // ori r3,r3
  MEM(0x80003108u) = 0x7c6903a6u;                               // mtctr r3
  MEM(0x8000310cu) = 0x4e800420u;                               // bctr
  MEM(0x8016ee88u) = MEM(0x800340e0u) = 0x4e800020u;            // blr
  MEM(0xcc002048u) = 0x28280000u;                 // A picture 640 pixels wide
  MEM(0xcc00201cu) = 0x10000000u | FRAMEBUFFER >> 5;
  MEM(0xcc003000u) = 0x10000;                     // The reset button is up.
  return CODE->entry;
}

// Every two bytes after that are a number of frames and the buttons held in them. Each word out is what
// the middle of the bar was in the last one, or 0 without a bar.
void game(void)
{
  volatile u32* bar = (volatile u32*)(0xc0000000u | FRAMEBUFFER) + 42 * 320 + 24 + 45;
  static u8 pads[48];
  pads[12 + 10] = pads[24 + 10] = pads[36 + 10] = 0xff;  // Only the first controller is there.
  u8 in[2] = {0, 0};
  do
  {
    for (u32 i = 0; i < in[0]; i++)
    {
      pads[1] = in[1];
      pads[2]++;  // Its stick moves, so that each frame is worth recording.
      *bar = 0;
      ((void (*)(u8*))CODE->hooks[0])(pads);
      ((void (*)(void))CODE->hooks[1])();
    }
    u32 out = *bar;
    sys(WRITE, 1, (u32)&out, 4, 0, 0, 0);
  } while (sys(READ, 0, (u32)in, 2, 0, 0, 0) == 2);
  sys(EXIT, 0, 0, 0, 0, 0, 0);
}

u8 stack[16384] __attribute__((aligned(16)));
asm(".text\n.global _start\n_start:\n"
    "bl set_up\n mtctr 3\n bctr\n"
    ".global game_start\ngame_start:\n"
    "lis 1,stack+16368@ha\n addi 1,1,stack+16368@l\n"
    "lis 13,0x8040fa40@ha\n addi 13,13,0x8040fa40@l\n b game");
