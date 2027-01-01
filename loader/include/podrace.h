// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef __PODRACE_H__
#define __PODRACE_H__

#include <gctypes.h>

/**
 * Let the player turn Gecko codes on and change how the app runs, then set Nintendont up for what
 * was chosen. Needs the SD card and the controllers.
 */
void PodraceMenu(void);
// Where the load test keeps its blank memory card (NIN_CFG_MEMCARDEMU).
const char *PodraceTestCard(void);

/**
 * Get the recording ready: its file on the SD card, and the recorder for the game.
 * Does not return if there can be no recording, as the game is not to be played without one.
 * @param disc The first 8 bytes of the disc.
 */
void PodracePrepare(const u8 *disc);

/** Say why the game can't start, then go back to the Homebrew Channel. */
void PodraceRefuse(const char *why) __attribute__((noreturn));

#endif
