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
// A read of the disc, so that loads take as long as from a GameCube (podrace/README.md, "Loads").
// Seen: the game asked for it, and this holds it back. Started: the drive was told. DriveDone: the
// drive was seen to finish. Ended: the game was told.
void PodraceReadSeen(void);
void PodraceReadStarted(void);
void PodraceDriveDone(void);
void PodraceReadEnded(void);
// Whether reads may go straight from the drive to the game's memory (RealDI_DirectStart), and that
// the one just seen does.
bool PodraceDirect(void);
// Whether the read just seen is still being held back. The main loop asks each turn until it is not.
bool PodraceHolding(void);
void PodraceReadDirect(void);
// Reads are following one another, so the main loop should not wait between its turns.
bool PodraceHot(void);
void PodraceClose(void);
// The load test's blank memory card on the SD card, or NULL when someone plays.
const char *PodraceTestCard(void);
// The load test is over and its recording is on the SD card, so the console can go off.
bool PodraceTestOver(void);

#endif
