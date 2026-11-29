// SPDX-License-Identifier: GPL-2.0-or-later

// A game started by the console itself in place of a title installed on it, through kaiHEN's LayeredFS: what the menu asks of
// it (lfs_run.c, on the console only). The game's code and files are moved into sdmc:/kaihen/contents/<the title's folder>/,
// the game's saves put in the title's, and the system asked to start the title. The next start of the menu puts it all back.
// The way it is done is nx2-layered's (lfs_core.h, lfs_donor.h, shared with it; its layered/launcher.c), with the game's
// folders given when it starts rather than built in.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// What kaiHEN says of its LayeredFS.
typedef struct {
    int answered;      // kaiHEN answered at all (the menu runs under it)
    int protocol;      // its protocol's version; LayeredFS came with 13 (kaiHEN 20261128)
    int phase;         // HenLayeredFsPhase (-1: not asked: a kaiHEN without it)
    int usable;        // games can be started through it now
    char why[240];     // when not usable: why, in words
} LfsSupport;
void lfs_support(LfsSupport* out);

/// A game to start.
typedef struct {
    const char* home;       // the game's own folder: exefs/ (or exefs.nsp) and romfs.bin (or romfs/), as the C library takes it
    const char* data;       // nx2-flow's folder of the game (sdmc:/nx2-flow/<id>): its log is written there
    const char* saves;      // the folder of its saves on the card, one folder per user in it
    const char* mods;       // a folder of files laid over the game's (moved in as romfs/), or NULL
    const char* name;       // as shown
    uint64_t title;         // the game's title id
    int kind;               // 1 a compatibility-mode game, 2 a native game, 3 an enhanced edition, 4 a 32-bit compatibility-mode
                            // game (lfs_donor.h)
    int aspace;             // a 32-bit game's address space (its main.npdm's flags, bits 1-3); -1 not known
    uint64_t save, journal; // the size of a user's save, and of its journal, the game asks for (0 0: not known)
    int mode;               // 0 automatic, 1 the title the homebrew menu was opened over, 2 at random, 3 the title in `chosen`
    uint64_t chosen;
    int self;               // it may run in place of its own installed copy
    int warned;             // the user was told the title's save is smaller, and goes on: don't stop for it again
    int bits_ok;            // a 32-bit game: the user was told the title's kind can't be read (twice), and goes on
} LfsGame;

/// Starts a game. 0: the system is starting the title: the menu is to end now, at once (svcExitProcess). 1: set up, and the
/// title can't be started from here (its game card isn't in): `msg` says what to do. 2: not started: the title's save is
/// smaller than the game's (`msg` says so; with `warned` set, it is started all the same). 3: a 32-bit game, and the title's kind
/// can't be read (`msg`; with `bits_ok`, it is started all the same). -1: nothing done, `msg` says why.
int lfs_launch(const LfsGame* g, char* msg, size_t size);

/// The save of each user of the title the last start found too small (2 above), made as large as the game asks, each copied
/// to the card first. It can't be undone: asked first, in red. 0: done; -1: not all, `msg` says what.
int lfs_enlarge(char* msg, size_t size);

/// What an earlier start moved, put back (nx2-flow's, and nx2-layered's own). 0: done, or there was nothing; -1: not all
/// could be: `msg` says what. Its log is sdmc:/nx2-flow/layered-restore.txt.
int lfs_put_back(char* msg, size_t size);
/// Whether a start's moves are still in place (the menu then puts them back before anything else).
int lfs_in_place(void);

/// The titles a game of this kind can run in place of, the game's own installed copy among them when `self` is set: their ids
/// and names, at most `max`. -1 when the console's list of games can't be read.
int lfs_titles(int kind, int aspace, uint64_t game, int self, uint64_t* ids, char (*names)[80], int max);
/// The title the homebrew menu was opened over (an enhanced edition's by its 01 record).
uint64_t lfs_host_title(void);

#ifdef __cplusplus
}
#endif
