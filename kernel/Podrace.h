// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef __PODRACE_H__
#define __PODRACE_H__

#include "global.h"

// Open the recording the loader made, if it made one.
void PodraceInit(void);
// Where the game starts: its own start, or the recorder's, which goes on to it.
u32 PodraceEntry(u32 GameEntry);
// Write a finished block of the recording to the SD card, when that can't hold the game up.
void PodraceUpdate(void);
void PodraceClose(void);

#endif
