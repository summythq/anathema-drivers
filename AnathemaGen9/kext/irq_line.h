// irq_line: who owns the chip's interrupt line (SPEC D19, D20; DESIGN.md "Completion interrupt"). No IOKit in it: the service supplies
// the registers, the core's call and the event source, so tests/irq_test.cpp runs all of it on the build machine.
//
// The master enable (44200h bit 31) lets every graphics interrupt through, the display's too. It is set only while every other enable
// register behind it reads zero, nothing else but it is written, and it goes back to what was found when the line is let go.
//
// The order that keeps the core safe: arm() lets the handler at the core; disarm() takes that back and returns only when no handler is
// inside. A handler that the system still calls afterwards touches nothing. All calls but handle() come from one thread at a time
// (accel_g9 makes them under its lock); handle() is the filter in interrupt context: no lock, no allocation, no log.
//
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace g9irq {

constexpr uint32_t MASTER = 0x44200, MASTER_ON = 1u << 31;		// HARDWARE.md 18
// every other enable register whose interrupts the master lets through. HARDWARE.md 18 has the pages
struct Enable { uint32_t reg, mask; };
constexpr Enable OTHERS[] = {
	{0x4430C, 0xFFFF0000},		// GT 0: the blitter's half (the render half is the core's)
	{0x4431C, 0xFFFFFFFF},		// GT 1: video
	{0x4432C, 0xFFFFFFFF},		// GT 2: power management
	{0x4433C, 0xFFFFFFFF},		// GT 3: video enhancement
	{0x4440C, 0xFFFFFFFF},		// display pipe A
	{0x4441C, 0xFFFFFFFF},		// display pipe B
	{0x4442C, 0xFFFFFFFF},		// display pipe C
	{0x4444C, 0xFFFFFFFF},		// display ports
	{0x4446C, 0xFFFFFFFF},		// display miscellaneous
	{0x4448C, 0xFFFFFFFF},		// audio codec
	{0x444EC, 0xFFFFFFFF},		// power controller
	{0xC400C, 0xFFFFFFFF},		// south display (PCH)
};
// so many calls in a row that were not the core's: something else raises the line, and the master's off and on makes an edge of it each
// time. The line is given up
constexpr uint32_t STRANGERS = 1000;

enum Why : uint32_t { ARMED, NO_MSI, NO_SOURCE, MASTER_MUTE, ENABLED_ELSEWHERE, STORM, WHYS };
const char *whyText(Why w);

struct Host {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t v);
	bool (*ours)(void *ctx);			// g9Interrupt
	void (*wake)(void *ctx);			// the pump
	void (*pause)(void *ctx);			// a moment, while a handler is waited for
	// the event source: the handler is registered before the line is first switched on
	void (*enable)(void *ctx);
	void (*disable)(void *ctx);
	void (*remove)(void *ctx);			// unregister for good
	// why there is no interrupt, each reason once. reg, value: the enable that was on (ENABLED_ELSEWHERE)
	void (*say)(void *ctx, Why why, uint32_t reg, uint32_t value);
};

struct Line {
	Host h;
	uint32_t armed, inside, storm;		// atomics
	uint32_t strangers;			// the handler's
	uint32_t found, said;
	bool on, gone;
};

Why arm(Line *l);			// ARMED, or why not, and then nothing was written
void disarm(Line *l);			// no handler is inside or will reach the core; the master as found
void handle(Line *l);
void say(Line *l, Why why, uint32_t reg = 0, uint32_t value = 0);
inline bool storm(const Line *l) { return __atomic_load_n(&l->storm, __ATOMIC_ACQUIRE); }

// what accel_g9 calls (AccelG9Line), ctx a Line: at start and after a wake; before a sleep or at a lost chip; before g9Stop
void lineOn(void *line);
void lineOff(void *line);
void lineGone(void *line);

}
