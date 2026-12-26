// accel_g9: accel.h (the boundary of the shared GPU user client, gpuclient.cpp) on the Gen9 core g9.h. This header is what the IOKit
// service (kext/AnathemaGen9.cpp) and the tests use besides accel.h. accel_g9.cpp says at its top how it works.
// SPDX-License-Identifier: MIT
#pragma once
#include "accel.h"		// NVClean/src, unchanged
#include "g9.h"

// What the shared interface's header does not have yet (SPEC D11): numbers of nvc_accel_getparam, and our driver's number
enum {
	ANX_PARAM_SLICE_MASK = 0x120,
	ANX_PARAM_SUBSLICE_MASK,		// the same for every slice
	ANX_PARAM_EUS,				// enabled, in all
	ANX_PARAM_TIMESTAMP_HZ,			// of the render engine's timestamp; 0: not known
	ANX_PARAM_TIMESTAMP,			// that timestamp now; 0 while asleep or lost
	ANX_PARAM_DEVICE_LOST,			// 0 while the connection is fine, else 1
	ANX_DRIVER_GEN9 = 9,			// AGPU_PARAM_DRIVER
};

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

// Mains or battery, for the core's clock times: at the start and whenever it changes (g9SetBattery and nothing else)
void accel_g9_battery(bool battery);

// The completion interrupt (SPEC D19, D20), when the core was started with G9Config.interrupts and a handler is registered. Its owner's
// calls, all made under accel_g9's lock: on now and after every wake, off before a sleep and when the chip is lost, gone (off and the
// handler unregistered) before g9Stop. The handler takes no lock: it calls g9Interrupt and, when that says so, accel_g9_irq_wake
struct AccelG9Line { void *ctx; void (*on)(void *ctx); void (*off)(void *ctx); void (*gone)(void *ctx); };
void accel_g9_line(const AccelG9Line *line);		// after accel_g9_attach
void accel_g9_line_off(void);				// for a shutdown
void accel_g9_irq_wake(void);				// from interrupt context: the pump comes now
uint32_t accel_g9_step(void);				// us: how long the pump sleeps next while work is out. For tests

// How long a call of a program waits before its connection is given up (ns); 0 leaves the value. For tests
void accel_g9_limits(uint64_t unmap, uint64_t push, uint64_t killed);

// Not in accel.h, and the unchanged client never calls it (notes/CLIENT-WISHES.md 1): 1 when the chip is lost and may still reach the
// pages of this memory object, so that they must never be given back
extern "C" int nvc_accel_bo_keep(nvc_accel_bo *bo);
