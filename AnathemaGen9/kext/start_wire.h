// start_wire: what connects the state machine (start_record.h) to the note's disk work (start_store.h) and to the service: it
// feeds the events in and does what the actions say. No IOKit in it, so tests/store_test.cpp runs it on the build machine.
// One thread calls all of it.
// SPDX-License-Identifier: MIT
#pragma once
#include "start_record.h"

namespace g9start {

struct Host {
	void *ctx;
	bool (*isWindowServer)(void *ctx, int pid);	// alive and it
	void (*watch)(void *ctx);			// count the frames that reach the screen from now
	uint32_t (*watched)(void *ctx);
	void (*offer)(void *ctx);
	void (*takeAway)(void *ctx, const char *why);
	void (*kill)(void *ctx, int pid);
};

struct Wire {
	Machine machine;
	uint32_t stage;		// 0 nothing yet (or over), 1 reading the note, 2 running
	uint32_t touch;		// the proofs may run now
	uint32_t mode;		// anxgen9
	const char *build;
	int wsPid;
	uint64_t tickedAt, lookedAt;
};

void wireBegin(Wire *w, const Host &h, const char *build, uint32_t mode);
// pid: a window server that tried to open since the last call (0: none). true, once: run the proofs now and then wireProofs
bool wireStep(Wire *w, const Host &h, int pid, uint64_t now, bool lost, bool noVulkan);
void wireProofs(Wire *w, const Host &h, bool passed, Use use, uint64_t now);
void wireWake(Wire *w, uint64_t now);
void wireShutdown(Wire *w, const Host &h);	// returns when the note is written, or after 2 s

}
