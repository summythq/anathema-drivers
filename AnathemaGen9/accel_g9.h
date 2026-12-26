// accel_g9: accel.h (the boundary of the shared GPU user client, gpuclient.cpp) on the Gen9 core g9.h. This header is what the IOKit
// service (kext/AnathemaGen9.cpp) and the tests use besides accel.h. accel_g9.cpp says at its top how it works.
// SPDX-License-Identifier: MIT
#pragma once
#include "accel.h"		// NVClean/src, unchanged
#include "g9.h"

struct AccelG9Info {
	uint16_t vendor, device, subvendor, subdevice;
	uint8_t bus, dev, fn, revision;
	uint64_t memory;		// the machine's, in bytes: the budget for page tables comes from it
};

bool accel_g9_init(void);				// the lock; before anything else, from one thread
// From here the calls of accel.h work on this core. The core is ours until accel_g9_detach.
void accel_g9_attach(G9 *core, const AccelG9Info *info);
// Connections that are open stay and hear that the device is gone; g9Stop. Its result (G9_OK, G9_ELOST); G9_OK with no core
int accel_g9_detach(void);

// The core's worker thread (SPEC D5): pump, then idle(its result), until it is time to stop. kick ends a wait early.
bool accel_g9_pump(void);				// true: work is out, come back soon
void accel_g9_idle(bool busy);
void accel_g9_kick(void);
// From that thread: g9Sleep and g9Wake under the lock
bool accel_g9_sleep(void);
bool accel_g9_wake(void);

// For the safe start (start_record.h): has one program's work been finished? who: the calling thread's program (a pid, never 0),
// asked when a connection gets its address space. watch starts counting anew for that program's connections.
void accel_g9_who(int (*who)(void));
void accel_g9_watch(int pid);
uint32_t accel_g9_watched(void);			// jobs of its that the chip finished, as far as told

// For the safe start (start_record.h): has one program's work been finished? who: the calling thread's program (a pid, never 0),
// asked when a connection gets its address space. watch starts counting anew for that program's connections.
void accel_g9_who(int (*who)(void));
void accel_g9_watch(int pid);
uint32_t accel_g9_watched(void);			// jobs of its that the chip finished, as far as told

// How long a call of a program waits before its connection is given up (ns); 0 leaves the value. For tests
void accel_g9_limits(uint64_t unmap, uint64_t push, uint64_t killed);

// Not in accel.h, and the unchanged client never calls it (notes/CLIENT-WISHES.md 1): 1 when the chip is lost and may still reach the
// pages of this memory object, so that they must never be given back
extern "C" int nvc_accel_bo_keep(nvc_accel_bo *bo);
