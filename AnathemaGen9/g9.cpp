// The core behind g9.h: Gen9 render engine, execlists, one context at a time. DESIGN.md says how it stays safe.
// SPDX-License-Identifier: MIT
#include "g9.h"
#include "g9_regs.h"
#include <string.h>

using namespace g9r;

namespace {

// ---- chips and workarounds

constexpr G9Chip CHIPS[] = {
#define C(id, fam, gt, name) {id, fam, gt, name}
	// skl-vol04 p.16
	C(0x1902, G9_SKL, 1, "Skylake GT1"), C(0x1906, G9_SKL, 1, "Skylake GT1"), C(0x190B, G9_SKL, 1, "Skylake GT1"),
	C(0x1912, G9_SKL, 2, "Skylake GT2"), C(0x1916, G9_SKL, 2, "Skylake GT2"), C(0x191B, G9_SKL, 2, "Skylake GT2"),
	C(0x191D, G9_SKL, 2, "Skylake GT2"), C(0x191E, G9_SKL, 2, "Skylake GT2"), C(0x1923, G9_SKL, 3, "Skylake GT3"),
	C(0x1926, G9_SKL, 3, "Skylake GT3"), C(0x1927, G9_SKL, 3, "Skylake GT3"), C(0x192D, G9_SKL, 3, "Skylake GT3"),
	C(0x193B, G9_SKL, 4, "Skylake GT4"), C(0x193D, G9_SKL, 4, "Skylake GT4"),
	// kbl-vol04 p.14; Amber Lake: FACTS L16
	C(0x5902, G9_KBL, 1, "Kaby Lake GT1"), C(0x5906, G9_KBL, 1, "Kaby Lake GT1"), C(0x5912, G9_KBL, 2, "Kaby Lake GT2"),
	C(0x5916, G9_KBL, 2, "Kaby Lake GT2"), C(0x591A, G9_KBL, 2, "Kaby Lake GT2"), C(0x591B, G9_KBL, 2, "Kaby Lake GT2"),
	C(0x591D, G9_KBL, 2, "Kaby Lake GT2"), C(0x591E, G9_KBL, 2, "Kaby Lake GT2"), C(0x5926, G9_KBL, 3, "Kaby Lake GT3"),
	C(0x5927, G9_KBL, 3, "Kaby Lake GT3"), C(0x591C, G9_KBL, 2, "Amber Lake GT2"), C(0x87C0, G9_KBL, 2, "Amber Lake GT2"),
	// cfl-vol01 p.14-17; Amber and Whiskey Lake: FACTS L16
	C(0x3E90, G9_CFL, 1, "Coffee Lake GT1"), C(0x3E93, G9_CFL, 1, "Coffee Lake GT1"), C(0x3E99, G9_CFL, 1, "Coffee Lake GT1"),
	C(0x3E9C, G9_CFL, 1, "Coffee Lake GT1"), C(0x3E91, G9_CFL, 2, "Coffee Lake GT2"), C(0x3E92, G9_CFL, 2, "Coffee Lake GT2"),
	C(0x3E94, G9_CFL, 2, "Coffee Lake GT2"), C(0x3E96, G9_CFL, 2, "Coffee Lake GT2"), C(0x3E98, G9_CFL, 2, "Coffee Lake GT2"),
	C(0x3E9A, G9_CFL, 2, "Coffee Lake GT2"), C(0x3E9B, G9_CFL, 2, "Coffee Lake GT2"), C(0x3EA5, G9_CFL, 3, "Coffee Lake GT3"),
	C(0x3EA6, G9_CFL, 3, "Coffee Lake GT3"), C(0x3EA8, G9_CFL, 3, "Coffee Lake GT3"), C(0x3EA9, G9_CFL, 2, "Coffee Lake GT2"),
	C(0x87CA, G9_CFL, 2, "Amber Lake GT2"), C(0x3EA1, G9_CFL, 1, "Whiskey Lake GT1"), C(0x3EA4, G9_CFL, 1, "Whiskey Lake GT1"),
	C(0x3EA0, G9_CFL, 2, "Whiskey Lake GT2"), C(0x3EA3, G9_CFL, 2, "Whiskey Lake GT2"), C(0x3EA2, G9_CFL, 3, "Whiskey Lake GT3"),
	// cml-vol01 p.13-14
	C(0x9B41, G9_CML, 2, "Comet Lake GT2"), C(0x9BC4, G9_CML, 2, "Comet Lake GT2"), C(0x9BC5, G9_CML, 2, "Comet Lake GT2"),
	C(0x9BC6, G9_CML, 2, "Comet Lake GT2"), C(0x9BC8, G9_CML, 2, "Comet Lake GT2"), C(0x9BCA, G9_CML, 2, "Comet Lake GT2"),
	C(0x9BCC, G9_CML, 2, "Comet Lake GT2"), C(0x9BE6, G9_CML, 2, "Comet Lake GT2"), C(0x9BF6, G9_CML, 2, "Comet Lake GT2"),
	C(0x9B21, G9_CML, 1, "Comet Lake GT1"), C(0x9BA4, G9_CML, 1, "Comet Lake GT1"), C(0x9BA8, G9_CML, 1, "Comet Lake GT1"),
	C(0x9BAA, G9_CML, 1, "Comet Lake GT1"), C(0x9BAC, G9_CML, 1, "Comet Lake GT1"),
#undef C
};

enum : uint8_t { SKL = 1 << G9_SKL, KBL = 1 << G9_KBL, CFL = (1 << G9_CFL) | (1 << G9_CML), ALL = SKL | KBL | CFL };
// GT steppings as letters counted from A; an unknown revision is NEWEST. from is included, until is not.
enum : uint16_t { ST_A = 0, ST_B = 1, ST_C = 2, ST_D = 3, ST_E = 4, ST_F = 5, ST_G = 6, ST_H = 7, ST_I = 8, ST_J = 9, NEWEST = 255 };
constexpr uint16_t ANY = 256;

uint16_t stepping(uint8_t family, uint8_t revision) {
	if (family == G9_SKL)				// skl-vol04 p.15
		return revision == 6 ? ST_G : revision == 7 ? ST_H : revision == 9 ? ST_J : revision == 10 ? ST_I : NEWEST;
	if (family == G9_KBL) {				// FACTS L15
		constexpr uint16_t kbl[] = {NEWEST, ST_B, ST_C, ST_D, ST_F, ST_C, ST_D, ST_G};
		return revision < 8 ? kbl[revision] : uint16_t(NEWEST);
	}
	return NEWEST;					// CFL, CML: no stepping rules (FACTS L15)
}

// Written by the CPU after each reset: (old & ~clear) | set; clear = WHOLE: set alone (whole or masked registers)
constexpr uint32_t WHOLE = 0xFFFFFFFF;
struct Wa { uint32_t reg, clear, set; uint8_t chips; uint16_t from, until; };
constexpr Wa MMIO_WA[] = {
	{0x20D4, WHOLE, 0x00040004, ALL, 0, ANY},	// WaContextSwitchWithConcurrentTLBInvalidate, FACTS L15
	{0x20E0, WHOLE, 0x40004000, ALL, 0, ANY},	// per-context preemption control, FACTS L15
	{0x0D00, 0, 0x0000000E, ALL, 0, ANY},		// 0838, skl-vol16 p.38, kbl-vol16 p.13
	{0x4090, 0, 1u << 8, SKL | KBL, 0, ANY},	// WaDisableKillLogic, FACTS L15
	{0x4090, 0, 1u << 25, ALL, 0, ANY},		// WaDisableHDCInvalidation, FACTS L15
	{0x4AB0, 0, 1u << 18, KBL | CFL, 0, ANY},	// WaInPlaceDecompressionHang, FACTS L15
	{0x4AB0, 0, 1u << 18, SKL, 0, ST_H},		// same
	{0x4AB8, 0, 1u << 28, KBL, 0, ST_C},		// WaDisableDynamicCreditSharing, FACTS L15; 0865, kbl-vol16 p.14
	{0x4DD4, WHOLE, 0x67F1427F, ALL, 0, ANY},	// WaIncreaseDefaultTLBEntries, FACTS L15
	{0x940C, 0, 1u << 14, ALL, 0, ANY},		// WaDisableGafsUnitClkGating, FACTS L15
	{0x9400, 0, 1u << 22, KBL, 0, ST_C},		// WaDisableGamClockGating (0860/0864, kbl-vol16 p.9-10), FACTS L23
	{0x9430, 0, 1u << 14, KBL, 0, ST_C},		// WaDisableSDEUnitClockGating (0574, kbl-vol16 p.7: "until B0", B0 too: FACTS L23)
	{0x9044, 0, 1u << 30, ALL, 0, ANY},		// WAC6entrylatency, FACTS L23; in no workaround volume here
	{0x9424, 1u << 0, 0, SKL, 0, ANY},		// WaDisableDopClockGating, FACTS L23: render DOP clock gating off (skl-vol02c, 9424h)
	{0x83A4, WHOLE, 0xFFFF0020, KBL, 0, ST_B},	// 0581, kbl-vol16 p.7
	{0xB004, 0, 1u << 7, ALL, 0, ANY},		// WaEnableGapsTsvCreditFix, FACTS L15
	{0xB008, 1u << 0, 0, ALL, 0, ANY},		// L3 atomics off, FACTS L15
	{0xB11C, 1u << 8, 1u << 2, ALL, 0, ANY},	// WaEnableLbsSlaRetryTimerDecrement, L3 atomics off, FACTS L15
	{L3SQCREG4, WHOLE, L3SQCREG4_OURS, ALL, 0, ANY},	// WaOCLCoherentLineFlush, L3 atomics off, FACTS L15
};

// Masked registers of the context image, loaded once by the first context whose image all others copy
constexpr Wa CONTEXT_WA[] = {
	{0x2580, WHOLE, 0x00070004, ALL, 0, ANY},	// preemption at command level only (0551), FACTS L15
	{0x7004, WHOLE, 0x00420042, ALL, 0, ANY},	// Wa4x4STCOptimizationDisable (0556), WaDisablePartialResolveInVc
	{0x7014, WHOLE, 0x01000100, CFL, 0, ANY},	// WaToEnableHwFixForPushConstHWBug, FACTS L15
	{0x7014, WHOLE, 0x01000100, KBL, ST_C, ANY},	// same
	{0x7300, WHOLE, 0x80308030, ALL, 0, ANY},	// WaForce(ContextSaveRestore|Enable)NonCoherent (0540, 0550)
	{0x7300, WHOLE, 0x40004000, SKL, ST_E, ANY},	// 0776, skl-vol16 p.33
	{0xE100, WHOLE, 0x00100010, KBL | CFL, 0, ANY},	// WaDisableSbeCacheDispatchPortSharing, FACTS L15
	{0xE180, WHOLE, 0x20002000, ALL, 0, ANY},	// WaDisableSTUnitPowerOptimization
	{0xE184, WHOLE, 0x00020002, ALL, 0, ANY},	// WaDisableSamplerPowerBypassForSOPingPong (0831)
	{0xE188, WHOLE, 0x00080000, ALL, 0, ANY},	// WaCcsTlbPrefetchDisable
	{0xE194, WHOLE, 0x00140014, ALL, 0, ANY},	// WaEnableYV12BugFix..., WaEnableSamplerGPGPUPreemptionSupport
	{0xE4F0, WHOLE, 0x81008100, ALL, 0, ANY},	// WaClearFlowControlGpgpuContextSave, WaDisablePartialInstShootdown
};

// ---- sizes and limits

constexpr uint32_t PAGE = 4096;
constexpr uint32_t RING_PAGES = 4, RING_BYTES = RING_PAGES * PAGE;
constexpr uint32_t TURN_BATCHES = 16;			// batches a client alone may put into a turn
constexpr uint32_t TURN_BYTES = 4096;			// no turn writes more ring than this
constexpr uint32_t SWITCH_LINES = 16;			// cache lines of the batch run at a context restore
constexpr uint32_t QUEUE = 1024;			// batches waiting per client
static_assert(QUEUE >= G9_IDLE_ROOM && TURN_BATCHES >= G9_JOB_BATCHES, "promises of g9.h");
constexpr uint32_t SLOT_GOLDEN = 0, SLOT_KERNEL = 1, SLOT_CLIENT = 2, SLOTS = SLOT_CLIENT + G9_CLIENTS;
// Our window of the global table: shared pages, all rings and fence pages, all images; a scratch page behind every object.
// A fence is written by our ring alone: no command of a client's batch can name its page (skl-vol06 p.48-51).
constexpr uint32_t GUARD = 64;				// behind the display's part
constexpr uint32_t AT_HWSP = 0, AT_WA = 2, AT_RINGS = 4;
constexpr uint32_t RING_STRIDE = RING_PAGES + 3;		// ring, scratch, fence, scratch
constexpr uint32_t AT_IMAGES = AT_RINGS + SLOTS * RING_STRIDE;
constexpr uint32_t WINDOW = AT_IMAGES + SLOTS * (IMAGE_PAGES + 1);

constexpr uint32_t STEP_US = 10;
constexpr uint32_t US_WAKE = 50000, US_IDLE = 100000, US_READY = 10000, US_GDRST = 10000, US_TLB = 10000, US_FIRST = 1000000;
constexpr uint32_t US_SLEEP = 1000000, US_MAILBOX = 2000;
// a storm: so many interrupts with no g9Pump between, or in NS_IRQ_WINDOW; or acknowledgements that don't take
constexpr uint32_t IRQ_UNPUMPED = 4096, IRQ_PER_WINDOW = 20000, IRQ_STUCK = 64;
constexpr uint64_t NS_IRQ_WINDOW = 100000000ull;
// SPEC D16: T1 and T2 on mains power, then on battery
constexpr uint64_t NS_CLOCK[2][2] = {{1000000000ull, 5000000000ull}, {100000000ull, 1000000000ull}};
constexpr uint64_t NS_LIMIT = 2000000000ull, NS_LEAVE = 200000000ull;

struct Table {						// one page of a client's tables
	G9Mem m;
	Table **kid;					// nullptr: a page table
	Table *next;					// in the list of those waiting for a TLB invalidation
	uint32_t used;					// present entries
};

struct Context { G9Mem image, ring, fence; uint32_t slot, tail; };

struct Queued { uint64_t va; bool last; };

}

struct G9Client {
	Context x;
	Table *top;
	uint64_t seq, launched, ended, finished;
	uint64_t tlbWant, leftAt;
	bool dead, leaving, closing;
	uint32_t first, count;
	Queued q[QUEUE];
};

struct G9 {
	G9Ops ops;
	const G9Chip *chip;
	uint16_t step;
	uint32_t base;					// first entry of our window
	bool lost, asleep, draining, exposed;		// exposed: the chip has been given addresses of our memory
	bool idleSeen, keepTables;
	uint8_t clockPolicy;
	bool ringClock, mailboxGone;
	uint32_t low, efficient, high, asked;		// render clock in 50 MHz units; high 0: limits unknown, nothing is asked
	uint64_t doneAt, clockNs[2][2];		// when the last job ended; T1 and T2 on mains and on battery
	bool worked, battery;				// worked: a job has ended since the start or the last sleep
	G9Mem scratch, hwsp, wa, empty;			// empty: page tables of the contexts that have none
	Context golden, kernel;
	G9Client *clients[G9_CLIENTS];
	G9Client *active;
	uint32_t turnOf, csbRead, pwrClk;
	uint32_t sliceMask, subsliceMask, eus, timestampHz;
	uint32_t loose[5];
	uint64_t turn, turnLast, progressAt, limit;
	uint64_t tlbAsked, tlbDone, dmaPages;
	// completion interrupt. armed, dead, sincePump, stuck and count are also used by the interrupt handler: atomically
	bool irqWanted, irqStale, irqNoMasterSaid;
	uint32_t irqArmed, irqDead, irqSincePump, irqStuck;
	uint32_t irqImrOthers, irqIerOthers;		// the blitter's halves, as read when armed
	uint64_t irqCount, irqWindowAt, irqWindowCount;
	Table *limbo;
	G9Stats stats;
};

namespace {

uint32_t rd(G9 *h, uint32_t reg) { return h->ops.rd(h->ops.ctx, reg); }
void wr(G9 *h, uint32_t reg, uint32_t v) { h->ops.wr(h->ops.ctx, reg, v); }
void delay(G9 *h, uint32_t us) { h->ops.delay(h->ops.ctx, us); }
uint64_t now(G9 *h) { return h->ops.now(h->ops.ctx); }
void flush(G9 *h, const void *p, size_t n) { h->ops.flush(h->ops.ctx, p, n); }
void barrier(G9 *h) { h->ops.barrier(h->ops.ctx); }

// Counted in steps, not by the clock, so it ends even if the clock doesn't move. All ones is a chip that isn't there.
bool waitReg(G9 *h, uint32_t reg, uint32_t mask, uint32_t want, uint32_t us) {
	for (uint32_t i = 0; i <= us / STEP_US; i++) {
		uint32_t v = rd(h, reg);
		if (v != 0xFFFFFFFF && (v & mask) == want) return true;
		delay(h, STEP_US);
	}
	return false;
}

// ---- completion interrupt (SPEC D19)

template <typename T> T load(const T &v) { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); }
template <typename T> void store(T &v, T to) { __atomic_store_n(&v, to, __ATOMIC_RELEASE); }
template <typename T> T bump(T &v) { return __atomic_add_fetch(&v, T(1), __ATOMIC_ACQ_REL); }

bool irqNotify(const G9 *h) { return h->irqWanted && !load(h->irqDead); }

// Takes our bits out of the identity register. The register holds a second event back and shows it after the clear, hence the loop
bool irqTake(G9 *h) {
	uint32_t v = rd(h, GT0_IIR);
	if (v == 0xFFFFFFFF || !(v & IRQ_OURS)) return false;
	for (uint32_t i = 0; i < 3 && (v & IRQ_OURS); i++) {
		wr(h, GT0_IIR, v & IRQ_OURS);
		v = rd(h, GT0_IIR);
		if (v == 0xFFFFFFFF) return true;
	}
	if (v & IRQ_OURS) bump(h->irqStuck);
	return true;
}

// around every reset, sleep and stop: nothing of the render engine reaches the line. The mask in the engine needs force wake
void irqDisarm(G9 *h) {
	if (!h->irqWanted || h->lost) return;
	store(h->irqArmed, 0u);
	wr(h, GT0_IER, rd(h, GT0_IER) & GT0_OTHERS);
	wr(h, GT0_IMR, rd(h, GT0_IMR) | GT0_RENDER);
	wr(h, IMR, 0xFFFFFFFF);
}

// whatever firmware or a reset left in the render half is replaced; the blitter's half stays as found
void irqArm(G9 *h) {
	if (!irqNotify(h) || h->lost || h->asleep) return;
	uint32_t ier = rd(h, GT0_IER), imr = rd(h, GT0_IMR);
	if (ier == 0xFFFFFFFF && imr == 0xFFFFFFFF) return;
	h->irqIerOthers = ier & GT0_OTHERS;
	h->irqImrOthers = imr & GT0_OTHERS;
	wr(h, GT0_IER, h->irqIerOthers);
	wr(h, GT0_IMR, h->irqImrOthers | GT0_RENDER);
	wr(h, GT0_IIR, GT0_RENDER);			// old events, twice for the one held back
	wr(h, GT0_IIR, GT0_RENDER);
	wr(h, IMR, ~IRQ_OURS);
	wr(h, GT0_IMR, h->irqImrOthers | (GT0_RENDER & ~IRQ_OURS));
	h->irqStale = false;
	h->irqWindowAt = now(h);
	h->irqWindowCount = load(h->irqCount);
	store(h->irqSincePump, 0u);
	store(h->irqStuck, 0u);
	store(h->irqArmed, 1u);
	wr(h, GT0_IER, h->irqIerOthers | IRQ_OURS);
	if (!h->irqNoMasterSaid && !(rd(h, MASTER_INT) & MASTER_INT_ENABLE)) {
		h->irqNoMasterSaid = true;
		h->ops.log(h->ops.ctx, "g9: the master interrupt control is off and is the line owner's to set: nothing arrives until then\n");
	}
}

// From g9Pump: notices a storm, and clears a bit that stayed from one call to the next, as it would let no further edge through
void irqLook(G9 *h) {
	if (!load(h->irqArmed)) return;
	store(h->irqSincePump, 0u);
	uint64_t t = now(h), n = load(h->irqCount);
	if (t - h->irqWindowAt >= NS_IRQ_WINDOW) {
		if (n - h->irqWindowCount > IRQ_PER_WINDOW) {
			g9InterruptOff(h);
			h->ops.log(h->ops.ctx, "g9: interrupt storm; polling only from now on\n");
			return;
		}
		h->irqWindowAt = t;
		h->irqWindowCount = n;
	}
	bool pending = rd(h, GT0_IIR) & IRQ_OURS;
	if (pending && h->irqStale) {
		irqTake(h);
		pending = false;
	}
	h->irqStale = pending;
}

// ---- render clock (FACTS L19, L20). Its registers are the power controller's, outside the engine: writes need no force wake

void clockWrite(G9 *h, uint32_t units) {
	wr(h, CLOCK_ASK, (units * 3) << 23);
	h->asked = units;
}

// before the engine is left alone for good or for a sleep
void clockRest(G9 *h) {
	if (h->clockPolicy != G9_CLOCK_LEAVE && h->asked && !h->lost) clockWrite(h, h->low);
}

bool workWaits(const G9 *h) {
	if (h->active) return true;
	for (const G9Client *c : h->clients)
		if (c && c->count) return true;
	return false;
}

uint32_t clockWanted(G9 *h) {
	switch (h->clockPolicy) {
	case G9_CLOCK_LOW: return h->low;
	case G9_CLOCK_EFFICIENT: return h->efficient;
	case G9_CLOCK_HIGH: return h->high;
	default: break;
	}
	if (workWaits(h)) return h->high;
	if (!h->worked) return h->low;
	uint64_t since = now(h) - h->doneAt;
	const uint64_t *t = h->clockNs[h->battery];
	return since < t[0] ? h->high : since < t[1] ? h->efficient : h->low;
}

// writes only on a change
void clockUpdate(G9 *h) {
	if (h->clockPolicy == G9_CLOCK_LEAVE || !h->high || h->asleep || h->lost) return;
	uint32_t want = clockWanted(h);
	if (want != h->asked) clockWrite(h, want);
}

// everything, in the order of FACTS L19: at start, after a sleep, and again after a reset, whose effect on these is not known
void clockSetup(G9 *h) {
	if (h->clockPolicy == G9_CLOCK_LEAVE || !h->high) return;
	wr(h, CLOCK_ASK_VIDEO, (h->efficient * 3) << 23);
	wr(h, CLOCK_HYSTERESIS, CLOCK_HYSTERESIS_VALUE);
	wr(h, CLOCK_INTERRUPTS, CLOCK_INTERRUPTS_MASKED);
	clockWrite(h, clockWanted(h));
	wr(h, CLOCK_CONTROL, CLOCK_CONTROL_ON);
}

void readClockLimits(G9 *h) {
	uint32_t v = rd(h, CLOCK_LIMITS), high = v & 0xFF, eff = (v >> 8) & 0xFF, low = (v >> 16) & 0xFF;
	if (v == 0xFFFFFFFF || !low || high <= low || high > CLOCK_LIMIT_SANE) return;		// nothing is asked then
	h->low = low;
	h->high = high;
	h->efficient = eff < low ? low : eff > high ? high : eff;
}

// The mailbox serves the whole PC: each wait is short, and the first thing that goes wrong is the last time it is touched
bool mailbox(G9 *h, uint32_t command, uint32_t data) {
	if (h->mailboxGone) return false;
	bool ok = waitReg(h, PCODE_BOX, PCODE_BUSY, 0, US_MAILBOX);
	if (ok) {
		wr(h, PCODE_DATA, data);
		wr(h, PCODE_DATA1, 0);
		wr(h, PCODE_BOX, PCODE_BUSY | command);
		ok = waitReg(h, PCODE_BOX, PCODE_BUSY, 0, US_MAILBOX) && !(rd(h, PCODE_BOX) & PCODE_STATUS);
	}
	if (!ok) {
		h->mailboxGone = true;
		h->ops.log(h->ops.ctx, "g9: the power controller's mailbox failed; it is left alone from now on\n");
	}
	return ok;
}

// SPEC D17: a minimum ring clock of twice each render clock (FACTS L21)
void ringTable(G9 *h) {
	if (!h->ringClock || !h->high) return;
	for (uint32_t g = h->high; g >= h->low; g--)		// low is at least 1
		if (!mailbox(h, PCODE_RING_TABLE, g | (g << 16))) return;
}

void lose(G9 *h, const char *why) {
	if (h->lost) return;
	h->lost = true;
	store(h->irqArmed, 0u);				// the handler leaves a lost chip alone too
	h->ops.log(h->ops.ctx, "g9: %s; the engine is given up, %llu pages may still be in its reach\n", why,
	           static_cast<unsigned long long>(h->dmaPages));
}

// ---- memory

// once lost, nothing the chip was ever told about goes back
bool keeping(const G9 *h) { return h->lost && h->exposed; }

void freeDma(G9 *h, G9Mem *m) {
	if (!m->cpu || keeping(h)) return;
	h->dmaPages -= m->pages;
	h->ops.free(h->ops.ctx, m);
	*m = G9Mem{};
}

bool dma(G9 *h, uint32_t pages, G9Mem *m) {
	*m = G9Mem{};
	if (!h->ops.alloc(h->ops.ctx, pages, m)) return false;
	m->pages = pages;
	h->dmaPages += pages;
	for (uint32_t i = 0; i < pages; i++)
		if ((m->bus[i] & (PAGE - 1)) || m->bus[i] >= HAW_LIMIT) {
			freeDma(h, m);
			return false;
		}
	flush(h, m->cpu, size_t(pages) * PAGE);		// the zeros must be what the chip reads
	return true;
}

// ---- global table

void gttWrite(G9 *h, uint32_t at, uint64_t pte) { h->ops.wrPte(h->ops.ctx, h->base + at, pte); }

void gttCommit(G9 *h) {
	barrier(h);
	wr(h, GFX_FLSH_CNT, 1);
	(void)h->ops.rdPte(h->ops.ctx, h->base);
}

uint32_t addr(const G9 *h, uint32_t at) { return (h->base + at) * PAGE; }		// below 4 GB, checked in g9Start
uint32_t ringAt(uint32_t slot) { return AT_RINGS + slot * RING_STRIDE; }
uint32_t fenceAt(uint32_t slot) { return ringAt(slot) + RING_PAGES + 1; }
uint32_t imageAt(uint32_t slot) { return AT_IMAGES + slot * (IMAGE_PAGES + 1); }

void gttObject(G9 *h, uint32_t at, const G9Mem &m) {
	for (uint32_t i = 0; i < m.pages; i++) gttWrite(h, at + i, m.bus[i] | PTE_PRESENT);
}

void gttScratch(G9 *h, uint32_t at, uint32_t n) {
	for (uint32_t i = 0; i < n; i++) gttWrite(h, at + i, h->scratch.bus[0] | PTE_PRESENT);
}

void gttContext(G9 *h, const Context &x) {
	gttObject(h, imageAt(x.slot), x.image);
	gttObject(h, ringAt(x.slot), x.ring);
	gttObject(h, fenceAt(x.slot), x.fence);
}

void gttAll(G9 *h) {
	gttScratch(h, 0, WINDOW);
	gttObject(h, AT_HWSP, h->hwsp);
	gttObject(h, AT_WA, h->wa);
	gttContext(h, h->golden);
	gttContext(h, h->kernel);
	for (G9Client *c : h->clients)
		if (c && !c->closing) gttContext(h, c->x);
	h->exposed = true;
	gttCommit(h);
}

// ---- per-process tables

void freeTable(G9 *h, Table *t) {
	freeDma(h, &t->m);
	if (t->kid) h->ops.unheap(h->ops.ctx, t->kid, 512 * sizeof(Table *));
	h->ops.unheap(h->ops.ctx, t, sizeof(Table));
}

Table *newTable(G9 *h, bool leaf) {
	Table *t = static_cast<Table *>(h->ops.heap(h->ops.ctx, sizeof(Table)));
	if (!t) return nullptr;
	if (!leaf) t->kid = static_cast<Table **>(h->ops.heap(h->ops.ctx, 512 * sizeof(Table *)));
	if ((!leaf && !t->kid) || !dma(h, 1, &t->m)) {
		freeTable(h, t);
		return nullptr;
	}
	return t;
}

// four levels at most
void freeTree(G9 *h, Table *t) {
	if (!t) return;
	if (t->kid)
		for (uint32_t i = 0; i < 512; i++) freeTree(h, t->kid[i]);
	freeTable(h, t);
}

uint32_t index(uint64_t va, uint32_t level) { return uint32_t(va >> (12 + 9 * level)) & 511; }

void setEntry(G9 *h, Table *t, uint32_t i, uint64_t v) {
	uint64_t *e = static_cast<uint64_t *>(t->m.cpu) + i;
	*e = v;
	flush(h, e, sizeof(*e));
}

// the page table for va, made on the way if missing
Table *leafFor(G9 *h, G9Client *c, uint64_t va) {
	Table *t = c->top;
	for (uint32_t level = 3; level; level--) {
		uint32_t i = index(va, level);
		if (!t->kid[i]) {
			Table *k = newTable(h, level == 1);
			if (!k) return nullptr;
			barrier(h);			// the new table is in memory before anything points to it
			t->kid[i] = k;
			t->used++;
			setEntry(h, t, i, k->m.bus[0] | PTE_PRESENT | PTE_WRITE);
		}
		t = t->kid[i];
	}
	return t;
}

void askTlb(G9 *h) { h->tlbAsked = h->tlbDone + 1; }

// Walks [va, end) skipping what has no table. clear: removes the pages. Empty tables are unhooked either way and wait in limbo.
// Returns whether anything was taken out. mapped: only asks whether any page in the range is present.
bool walk(G9 *h, G9Client *c, uint64_t va, uint64_t end, bool clear, bool *mapped) {
	bool changed = false;
	while (va < end) {
		Table *path[4] = {nullptr, nullptr, nullptr, c->top};
		uint32_t level = 3;
		while (level && path[level]->kid[index(va, level)]) {
			path[level - 1] = path[level]->kid[index(va, level)];
			level--;
		}
		uint64_t span = 1ull << (12 + 9 * (level ? level : 1));
		uint64_t next = (va | (span - 1)) + 1;
		if (!level) {
			Table *leaf = path[0];
			uint64_t *e = static_cast<uint64_t *>(leaf->m.cpu);
			for (uint64_t p = va; p < end && p < next; p += PAGE) {
				uint32_t i = index(p, 0);
				if (!(e[i] & PTE_PRESENT)) continue;
				if (mapped) *mapped = true;
				if (clear) {
					setEntry(h, leaf, i, 0);
					leaf->used--;
					changed = true;
				}
			}
		}
		if (!mapped)
			for (uint32_t l = level; l < 3; l++) {
				Table *t = path[l];
				if (t->used) break;
				uint32_t i = index(va, l + 1);
				setEntry(h, path[l + 1], i, 0);
				path[l + 1]->kid[i] = nullptr;
				path[l + 1]->used--;
				t->next = h->limbo;
				h->limbo = t;
				changed = true;
			}
		va = next;
	}
	if (changed) {
		barrier(h);
		askTlb(h);
	}
	return changed;
}

// Only between turns: the register asks for an engine without accesses under way (skl-vol02c p.741)
void gap(G9 *h) {
	if (h->active || h->asleep || h->lost || h->tlbDone >= h->tlbAsked) return;
	barrier(h);
	wr(h, TLB_CTRL, 1);
	if (!waitReg(h, TLB_CTRL, 1, 0, US_TLB)) {
		lose(h, "TLB invalidation did not finish");
		return;
	}
	h->tlbDone++;
	h->stats.tlbs++;
	while (h->limbo) {
		Table *t = h->limbo;
		h->limbo = t->next;
		freeTable(h, t);
	}
}

// ---- force wake, reset, engine registers

bool wakeAck(G9 *h, uint32_t d) {
	if (waitReg(h, FW_ACK[d], 1, 1, US_WAKE)) return true;
	// WaRsForcewakeAddDelayForAck (FACTS L5)
	for (uint32_t pass = 1; pass <= 10; pass++) {
		if (!waitReg(h, FW_ACK[d], FW_SPARE, 0, 1000)) break;
		wr(h, FW_REQ[d], FW_SPARE_SET);
		delay(h, 10 * pass);
		bool got = waitReg(h, FW_ACK[d], FW_SPARE, FW_SPARE, 1000);
		uint32_t v = rd(h, FW_ACK[d]);
		wr(h, FW_REQ[d], FW_SPARE_CLEAR);
		if (got && v != 0xFFFFFFFF && (v & 1)) return true;
	}
	return waitReg(h, FW_ACK[d], 1, 1, US_WAKE);
}

void forceRelease(G9 *h) {
	for (uint32_t d = 0; d < 3; d++) wr(h, FW_REQ[d], FW_CLEAR);
}

// held from start to stop: registers outside the context image must not be lost to a power state we don't manage
bool forceWake(G9 *h) {
	for (uint32_t d = 0; d < 3; d++) wr(h, FW_REQ[d], FW_ALL_CLEAR);
	for (uint32_t d = 0; d < 3; d++) {
		if (!waitReg(h, FW_ACK[d], 1, 0, US_WAKE)) return false;
		wr(h, FW_REQ[d], FW_SET);
	}
	for (uint32_t d = 0; d < 3; d++)
		if (!wakeAck(h, d)) return false;
	return true;
}

// The render engine alone (HW 11, FACTS L6). false: the chip did not answer
bool reset(G9 *h) {
	irqDisarm(h);
	h->stats.resets++;
	wr(h, MI_MODE, MI_MODE_STOP);
	waitReg(h, MI_MODE, MI_MODE_IDLE, MI_MODE_IDLE, US_IDLE);		// a hung engine may never say so
	uint32_t v = rd(h, RESET_CTRL);
	if (v == 0xFFFFFFFF) return false;
	bool ready = true;
	if (v & RESET_CAT) {
		wr(h, RESET_CTRL, RESET_CAT_CLEAR);
		ready = waitReg(h, RESET_CTRL, RESET_CAT, 0, US_READY);
	} else if (!(v & RESET_READY)) {
		wr(h, RESET_CTRL, RESET_REQUEST);
		ready = waitReg(h, RESET_CTRL, RESET_READY, RESET_READY, US_READY);
	}
	for (uint32_t i = 0; ready && i < 2; i++) {			// twice: FACTS L6
		wr(h, GDRST, GDRST_RENDER);
		ready = waitReg(h, GDRST, GDRST_RENDER, 0, US_GDRST);
	}
	delay(h, 50);
	wr(h, RESET_CTRL, RESET_RELEASE);
	if (ready) askTlb(h);						// kbl-vol05 p.135
	return ready;
}

void statusReset(G9 *h) {
	uint32_t *s = static_cast<uint32_t *>(h->hwsp.cpu);
	wr(h, CSB_PTR, CSB_PTR_RESET);
	(void)rd(h, CSB_PTR);
	for (uint32_t i = 0; i < 2 * CSB_ENTRIES; i++) s[HWSP_CSB + i] = 0xFFFFFFFF;
	s[HWSP_CSB_LAST] = CSB_ENTRIES - 1;
	flush(h, s, PAGE);
	wr(h, CSB_PTR, CSB_PTR_RESET);
	h->csbRead = CSB_ENTRIES - 1;
}

// entry 62 is ours, 63 is the hardware's and keeps what the chip has (both in one register)
uint32_t mocsL3LastValue(G9 *h) { return (rd(h, MOCS_L3_LAST) & 0xFFFF0000) | mocsL3(62); }

// everything outside the context images, after a reset
bool engineUp(G9 *h) {
	uint32_t fuse = rd(h, FUSE2);
	if (fuse == 0xFFFFFFFF) return false;
	uint32_t slices = (fuse >> 25) & 7, off = (fuse >> 20) & 15, s = 0, ss = 0, count = 0;
	h->sliceMask = slices;
	h->subsliceMask = ~off & 15;
	h->eus = 0;
	for (uint32_t i = 0; i < 3; i++) {
		if (!(slices & (1u << i))) continue;
		uint32_t bad = rd(h, EU_DISABLE + 4 * i);
		for (uint32_t bit = 0; bit < 32; bit++)
			if ((h->subsliceMask & (1u << (bit / 8))) && !(bad & (1u << bit))) h->eus++;
	}
	while (s < 2 && !(slices & (1u << s))) s++;
	while (ss < 3 && (off & (1u << ss))) ss++;
	for (uint32_t i = 0; i < 3; i++) count += (slices >> i) & 1;
	// skl-vol02c p.639 gives the register to GT3 and GT4; values: FACTS L14
	h->pwrClk = count > 1 ? 0x80040000u | (count << 15) | 0x88 : 0;
	wr(h, STEER, (rd(h, STEER) & ~0x0F000000u) | (s << 26) | (ss << 24));
	wr(h, PAT_LO, PAT_LO_VALUE);
	wr(h, PAT_HI, PAT_HI_VALUE);
	for (const Wa &w : MMIO_WA)
		if ((w.chips & (1u << h->chip->family)) && h->step >= w.from && h->step < w.until)
			wr(h, w.reg, w.clear == WHOLE ? w.set : (rd(h, w.reg) & ~w.clear) | w.set);
	// SPEC D10: clients may write 7014h. Safe between them because the chip saves it in each context's image (measured on 3e92, report of
	// 2026-12-25) and every restore is forced, so what one writes is in no other's. The other eleven slots open nothing
	for (uint32_t i = 0; i < 12; i++) wr(h, FORCE_TO_NONPRIV + 4 * i, i ? NOPID : CLIENT_CHICKEN);
	for (uint32_t i = 0; i < 5; i++)				// what a client may have left and no image holds
		if (h->loose[i] != 0xFFFFFFFF) wr(h, LOOSE_REGS[i], h->loose[i]);
	// the cache tables: images carry them and every restore loads them, so this only covers what runs without one (the first context)
	if (!h->keepTables) {
		for (uint32_t i = 0; i < MOCS_LLC_SET; i++) wr(h, MOCS_LLC + 4 * i, mocsLlc(i));
		for (uint32_t i = 0; i < MOCS_L3_REGS - 1; i++) wr(h, MOCS_L3 + 4 * i, mocsL3Reg(i));
		wr(h, MOCS_L3_LAST, mocsL3LastValue(h));
	}
	wr(h, HWSTAM, 0xFFFFFFFF);
	wr(h, IMR, 0xFFFFFFFF);
	wr(h, EMR, 0xFFFFFFFF);
	wr(h, EIR, 0xFFFFFFFF);
	wr(h, FAULT_REG, rd(h, FAULT_REG) & ~1u);
	wr(h, HWS_PGA, addr(h, AT_HWSP));
	if (rd(h, HWS_PGA) != addr(h, AT_HWSP)) return false;
	clockSetup(h);
	statusReset(h);
	wr(h, GFX_MODE, GFX_MODE_EXECLIST);
	wr(h, MI_MODE, MI_MODE_RUN);
	return true;
}

// of the render timestamp (FACTS L17); 0: what was read makes no sense
uint32_t timestampHz(G9 *h) {
	uint32_t source = rd(h, CLOCK_SOURCE);
	if (source == 0xFFFFFFFF) return 0;
	if (!(source & 1)) return 24000000u >> (3 - ((source >> 1) & 3));
	uint32_t v = rd(h, CLOCK_DIVIDE);
	if (!v || v == 0xFFFFFFFF) return 0;
	return ((v & 0x3FF) + 1) * 1000000u + 1000000u / (((v >> 12) & 15) + 1);
}

// ---- context images and rings

uint32_t *ringContext(const Context &x) { return static_cast<uint32_t *>(x.image.cpu) + PAGE / 4; }

// an image as software may fill it: ring context only (skl-vol06 p.21-23)
void freshImage(G9 *h, Context &x) {
	memset(x.image.cpu, 0, size_t(IMAGE_PAGES) * PAGE);
	uint32_t *r = ringContext(x);
	r[CTX_LRI1] = CTX_LRI1_VALUE;
	r[CTX_LRI2] = CTX_LRI2_VALUE;
	r[CTX_LRI3] = CTX_LRI3_VALUE;
	for (const CtxReg &c : CTX_REGS) r[c.dw] = c.reg;
	r[CTX_END] = MI_BATCH_BUFFER_END;
	flush(h, x.image.cpu, size_t(IMAGE_PAGES) * PAGE);
}

void copyGolden(G9 *h, Context &x) {
	flush(h, h->golden.image.cpu, size_t(IMAGE_PAGES) * PAGE);		// drop stale lines: the chip wrote it
	memset(x.image.cpu, 0, PAGE);
	memcpy(ringContext(x), ringContext(h->golden), size_t(IMAGE_PAGES - 1) * PAGE);
	ringContext(x)[CTX_TIMESTAMP] = 0;
	flush(h, x.image.cpu, size_t(IMAGE_PAGES) * PAGE);
}

void emit(Context &x, uint32_t v) {
	static_cast<uint32_t *>(x.ring.cpu)[x.tail / 4] = v;
	x.tail += 4;
}

void pipeControl(Context &x, uint32_t flags, uint32_t address = 0, uint64_t value = 0) {
	const uint32_t dw[6] = {PIPE_CONTROL, flags, address, 0, uint32_t(value), uint32_t(value >> 32)};
	for (uint32_t v : dw) emit(x, v);
}

// where the next turn starts; keeps a turn in one piece
uint32_t ringBegin(Context &x) {
	uint32_t head = x.tail;
	if (x.tail + TURN_BYTES > RING_BYTES) {
		memset(static_cast<uint8_t *>(x.ring.cpu) + x.tail, 0, RING_BYTES - x.tail);
		x.tail = 0;
	}
	return head;
}

void fence(G9 *h, Context &x, uint64_t value) {
	pipeControl(x, PC_CS_STALL);			// GPGPU mode wants one before a post-sync write (skl-vol02a p.1057-1064)
	uint32_t notify = irqNotify(h) ? PC_NOTIFY : 0;
	pipeControl(x, PC_FLUSH_ENABLE | PC_CS_STALL | PC_WRITE_IMM | PC_GGTT | notify, addr(h, fenceAt(x.slot)), value);
}

uint64_t readFence(G9 *h, const Context &x) {
	const volatile uint64_t *p = static_cast<const uint64_t *>(x.fence.cpu);
	flush(h, x.fence.cpu, 8);
	return *p;
}

// Writes into the image everything the driver owns, whatever the chip saved there. Returns the descriptor.
uint64_t arm(G9 *h, Context &x, uint32_t head, uint64_t pml4, uint32_t control, bool indirect) {
	uint32_t *r = ringContext(x);
	flush(h, x.ring.cpu, RING_BYTES);
	flush(h, r, PAGE);
	r[CTX_CONTROL] = control;
	r[CTX_HEAD] = head;
	r[CTX_TAIL] = x.tail;
	r[CTX_START] = addr(h, ringAt(x.slot));
	r[CTX_RING_CTL] = (RING_BYTES - PAGE) | 1;		// FACTS L11
	r[CTX_PER_CTX] = 0;
	r[CTX_INDIRECT] = indirect ? addr(h, AT_WA) | SWITCH_LINES : 0;
	r[CTX_INDIRECT_OFFSET] = INDIRECT_OFFSET_DEFAULT;
	r[CTX_PDP0_HI] = uint32_t(pml4 >> 32);
	r[CTX_PDP0_LO] = uint32_t(pml4);
	r[CTX_PWR_CLK] = h->pwrClk;
	if (r[CTX_MI_MODE_REG] == MI_MODE)			// a saved stop bit would come back (FACTS L1)
		r[CTX_MI_MODE_REG + 1] = (r[CTX_MI_MODE_REG + 1] | (MI_MODE_STOP_BIT << 16)) & ~MI_MODE_STOP_BIT;
	flush(h, r, PAGE);
	return (uint64_t(x.slot + 1) << 32) | addr(h, imageAt(x.slot)) | DESC_VALID | DESC_FORCE_PD | DESC_FORCE_RESTORE | DESC_LEGACY_48 |
	       DESC_PRIVILEGE;
}

void readStatus(G9 *h) {
	const uint32_t *s = static_cast<const uint32_t *>(h->hwsp.cpu);
	flush(h, s + HWSP_CSB, (HWSP_CSB_LAST - HWSP_CSB + 1) * 4);
	uint32_t last = *static_cast<const volatile uint32_t *>(s + HWSP_CSB_LAST);
	if (last == 0xFFFFFFFF || (last & 7) >= CSB_ENTRIES) return;
	barrier(h);
	while (h->csbRead != (last & 7)) {
		h->csbRead = (h->csbRead + 1) % CSB_ENTRIES;
		uint32_t reason = s[HWSP_CSB + 2 * h->csbRead];
		if (reason == 0xFFFFFFFF) continue;
		h->stats.statusEntries++;
		if (reason & CSB_ACTIVE_TO_IDLE) h->idleSeen = true;
	}
}

// second may be 0: an element that isn't valid
void submit(G9 *h, uint64_t first, uint64_t second) {
	readStatus(h);					// entries of the turn before don't speak for this one
	h->idleSeen = false;
	h->progressAt = now(h);
	barrier(h);
	wr(h, ELSP, uint32_t(second >> 32));			// element 1 first, high dword first (skl-vol02c p.639-640)
	wr(h, ELSP, uint32_t(second));
	wr(h, ELSP, uint32_t(first >> 32));
	wr(h, ELSP, uint32_t(first));
}

// first, then the kernel context: its fence shows that the first one has been saved and left (FACTS L4)
void launch(G9 *h, uint64_t first, uint32_t kernelControl) {
	uint32_t head = ringBegin(h->kernel);
	h->turn++;
	pipeControl(h->kernel, PC_CS_STALL);
	pipeControl(h->kernel, PC_CS_STALL | PC_TLB_INV | PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH);
	fence(h, h->kernel, h->turn);
	uint64_t second = arm(h, h->kernel, head, h->empty.bus[0], kernelControl, false);
	submit(h, first, second);
}

bool engineIdle(G9 *h) { return h->idleSeen || !(rd(h, EXECLIST_STATUS) & EXECLIST_BUSY); }

// waits out a submission of our own contexts
bool finishOwn(G9 *h, const Context *x) {
	for (uint32_t i = 0; i <= US_FIRST / STEP_US; i++) {
		readStatus(h);
		if ((!x || readFence(h, *x) == 1) && readFence(h, h->kernel) == h->turn && engineIdle(h)) return true;
		delay(h, STEP_US);
	}
	return false;
}

// After a reset, read-only lines may survive in L3: they go before any client's context is loaded (skl-vol07 p.749)
bool settle(G9 *h) {
	copyGolden(h, h->kernel);
	h->kernel.tail = 0;
	gap(h);							// the TLB, before the engine is used again (kbl-vol05 p.135)
	if (h->lost) return false;
	uint32_t head = ringBegin(h->kernel);
	pipeControl(h->kernel, PC_CS_STALL);
	pipeControl(h->kernel, 0);
	pipeControl(h->kernel, PC_CS_STALL | PC_INSTR_INV | PC_TEXTURE_INV | PC_VF_INV | PC_CONST_INV | PC_STATE_INV | PC_WRITE_IMM |
	            PC_STORE_INDEX, PPHWSP_SCRATCH);
	fence(h, h->kernel, ++h->turn);
	submit(h, arm(h, h->kernel, head, h->empty.bus[0], CTX_CONTROL_RESTORE, false), 0);
	if (!finishOwn(h, nullptr)) return false;
	irqArm(h);
	return true;
}

// ---- turns

void drop(G9Client *c) { c->first = c->count = 0; }

void retire(G9 *h, G9Client *c) {
	uint64_t v = readFence(h, c->x);
	if (v <= c->finished || v > c->launched) return;
	h->stats.jobs += v - c->finished;
	c->finished = c->ended = v;
	h->progressAt = now(h);
}

void ended(G9 *h) {
	h->doneAt = now(h);
	h->worked = true;
}

void endTurn(G9 *h) {
	G9Client *c = h->active;
	h->active = nullptr;
	ended(h);
	c->ended = c->dead || c->leaving ? c->seq : c->finished;
}

// Resets the engine under the active client and brings it up again. The client is finished with, whatever its fence says: it was on
// the engine, and nothing else may decide whether the engine is given up. hung: it ran over its limit
void abortTurn(G9 *h, bool hung) {
	G9Client *c = h->active;
	retire(h, c);
	if (hung) h->stats.hangs++;
	if (!reset(h) || !engineUp(h)) {
		lose(h, "the engine did not come out of reset");
		return;						// it stays active: its memory may be in use
	}
	c->dead = c->dead || hung;
	drop(c);
	c->launched = c->ended = c->seq;
	h->active = nullptr;
	ended(h);
	if (!settle(h)) lose(h, "the engine did not run after its reset");
}

void poll(G9 *h) {
	G9Client *c = h->active;
	retire(h, c);
	if (c->finished >= h->turnLast && readFence(h, h->kernel) == h->turn && engineIdle(h)) {
		endTurn(h);
		return;
	}
	uint64_t t = now(h);
	if (c->leaving && t - c->leftAt > NS_LEAVE) abortTurn(h, false);
	else if (t - h->progressAt > h->limit) abortTurn(h, true);
}

bool kblEarly(const G9 *h) { return h->chip->family == G9_KBL && h->step < ST_C; }

// D1: with anyone else waiting, a turn is one job
bool othersWait(const G9 *h, const G9Client *c) {
	for (const G9Client *o : h->clients)
		if (o && o != c && o->count) return true;
	return false;
}

void startTurn(G9 *h, G9Client *c) {
	bool shared = othersWait(h, c);
	Context &x = c->x;
	uint32_t head = ringBegin(x), taken = 0;
	while (c->count) {
		uint32_t n = 1;
		while (!c->q[(c->first + n - 1) % QUEUE].last) n++;
		if (taken && (shared || taken + n > TURN_BATCHES)) break;
		// old translations and read caches go before the job; a null PIPE_CONTROL precedes the VF one (skl-vol07 p.48-53)
		pipeControl(x, PC_CS_STALL);
		pipeControl(x, 0);
		if (kblEarly(h)) pipeControl(x, PC_DC_FLUSH);		// WaForGAMHang (FACTS L9)
		pipeControl(x, PC_CS_STALL | PC_TLB_INV | PC_INSTR_INV | PC_TEXTURE_INV | PC_VF_INV | PC_CONST_INV | PC_STATE_INV |
		            PC_WRITE_IMM | PC_STORE_INDEX, PPHWSP_SCRATCH);
		if (kblEarly(h)) pipeControl(x, PC_CS_STALL);
		for (uint32_t i = 0; i < n; i++) {
			uint64_t va = c->q[(c->first + i) % QUEUE].va;
			if (va >> 47) va |= 0xFFFF000000000000ull;		// canonical (skl-vol02a p.926-930)
			emit(x, MI_BATCH_BUFFER_START_PPGTT);
			emit(x, uint32_t(va));
			emit(x, uint32_t(va >> 32));
			emit(x, 0);
		}
		// what the job wrote reaches memory, and its translations go, before it counts as done
		pipeControl(x, PC_CS_STALL | PC_TLB_INV | PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH);
		fence(h, x, ++c->launched);
		c->first = (c->first + n) % QUEUE;
		c->count -= n;
		taken += n;
	}
	// STAGE 2: between two clients, EU registers, shared local memory and URB are to be wiped here by a context of our own
	// (notes/SCRUB.md). Until then SPEC.md item 9 is NOT met.
	uint64_t first = arm(h, x, head, c->top->m.bus[0], CTX_CONTROL_RESTORE, true);
	h->active = c;
	h->turnLast = c->launched;
	h->stats.switches++;
	clockUpdate(h);					// up before the job starts
	launch(h, first, CTX_CONTROL_RESTORE);
}

void schedule(G9 *h) {
	gap(h);
	if (h->lost || h->asleep || h->draining || h->active) return;
	for (uint32_t i = 1; i <= G9_CLIENTS; i++) {
		uint32_t n = (h->turnOf + i) % G9_CLIENTS;
		G9Client *c = h->clients[n];
		if (c && c->count) {
			h->turnOf = n;
			startTurn(h, c);
			return;
		}
	}
}

// ---- start

// the batch the chip runs each time it restores a client's context (skl-vol02c p.1083-1088); NOOPs fill the rest
void buildSwitchBatch(G9 *h) {
	uint32_t *b = static_cast<uint32_t *>(h->wa.cpu), n = 0;
	auto put = [&](uint32_t v) { b[n++] = v; };
	auto pc = [&](uint32_t flags, uint32_t address) {
		const uint32_t dw[6] = {PIPE_CONTROL, flags, address, 0, 0, 0};
		for (uint32_t v : dw) put(v);
	};
	auto lri = [&](uint32_t reg, uint32_t v) {
		put(MI_LOAD_REGISTER_IMM | 1);
		put(reg);
		put(v);
	};
	pc(PC_CS_STALL, 0);
	lri(L3SQCREG4, L3SQCREG4_FLUSH);		// WaFlushCoherentL3CacheLinesAtContextSwitch (0572)
	pc(PC_CS_STALL | PC_DC_FLUSH, 0);
	lri(L3SQCREG4, L3SQCREG4_OURS);			// also takes back what the last client put there
	pc(PC_CS_STALL | PC_L3_CLEAR_SLM | PC_STORE_INDEX | PC_WRITE_IMM, PPHWSP_SCRATCH);
	lri(0x7014, 0x10000000);			// reset "disable gather at set shader common slice" (skl-vol02c p.1085-1088)
	lri(0x2088, 0x00020002);			// FACTS L12
	lri(0x2090, 0x10001000);			// FACTS L12
	for (uint32_t i = 0; i < 5; i++)
		if (h->loose[i] != 0xFFFFFFFF) lri(LOOSE_REGS[i], h->loose[i]);
	flush(h, h->wa.cpu, PAGE);
}

void loadRegister(Context &x, uint32_t reg, uint32_t v) {
	emit(x, MI_LOAD_REGISTER_IMM | 1);
	emit(x, reg);
	emit(x, v);
	emit(x, 0);
}

// The first context sets the registers every image shall hold; once the chip has saved it, it is the pattern for all others
bool makeGolden(G9 *h) {
	freshImage(h, h->golden);
	freshImage(h, h->kernel);
	Context &x = h->golden;
	uint32_t head = ringBegin(x);
	pipeControl(x, PC_CS_STALL | PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH);
	for (const Wa &w : CONTEXT_WA)
		if ((w.chips & (1u << h->chip->family)) && h->step >= w.from && h->step < w.until) loadRegister(x, w.reg, w.set);
	// registers of the image are written by commands of a context (skl-vol07 p.56)
	if (!h->keepTables) {
		for (uint32_t i = 0; i < MOCS_LLC_SET; i++) loadRegister(x, MOCS_LLC + 4 * i, mocsLlc(i));
		for (uint32_t i = 0; i < MOCS_L3_REGS - 1; i++) loadRegister(x, MOCS_L3 + 4 * i, mocsL3Reg(i));
		loadRegister(x, MOCS_L3_LAST, mocsL3LastValue(h));
	}
	fence(h, x, 1);
	uint64_t first = arm(h, x, head, h->empty.bus[0], CTX_CONTROL_FIRST, false);
	launch(h, first, CTX_CONTROL_FIRST);
	return finishOwn(h, &x);
}

bool newContext(G9 *h, Context &x, uint32_t slot) {
	x.slot = slot;
	x.tail = 0;
	return dma(h, IMAGE_PAGES, &x.image) && dma(h, RING_PAGES, &x.ring) && dma(h, 1, &x.fence);
}

void freeContext(G9 *h, Context &x) {
	freeDma(h, &x.image);
	freeDma(h, &x.ring);
	freeDma(h, &x.fence);
}

void freeClient(G9 *h, G9Client *c) {
	freeTree(h, c->top);
	freeContext(h, c->x);
	h->ops.unheap(h->ops.ctx, c, sizeof(*c));
}

// engine off, our entries cleared, everything given back (or kept, if the chip doesn't answer)
void destroy(G9 *h) {
	if (!h->asleep) clockRest(h);
	if (h->exposed && !h->lost && !h->asleep) {
		if (!reset(h)) lose(h, "the engine did not answer the last reset");
		else {
			wr(h, MI_MODE, MI_MODE_STOP);
			h->active = nullptr;
			gap(h);
		}
	}
	if (h->exposed && !h->lost) {
		for (uint32_t i = 0; i < WINDOW; i++) gttWrite(h, i, 0);
		gttCommit(h);
		h->exposed = false;
	}
	for (G9Client *&c : h->clients)
		if (c) {
			freeClient(h, c);
			c = nullptr;
		}
	while (h->limbo) {
		Table *t = h->limbo;
		h->limbo = t->next;
		freeTable(h, t);
	}
	freeContext(h, h->golden);
	freeContext(h, h->kernel);
	freeDma(h, &h->scratch);
	freeDma(h, &h->hwsp);
	freeDma(h, &h->wa);
	freeDma(h, &h->empty);
}

bool badRange(uint64_t va, uint64_t pages) {
	constexpr uint64_t SPACE = 1ull << 48;
	return (va & (PAGE - 1)) || !pages || va >= SPACE || pages > (SPACE - va) / PAGE;
}

}

// ---- g9.h

const G9Chip *g9Probe(uint16_t device) {
	for (const G9Chip &c : CHIPS)
		if (c.device == device) return &c;
	return nullptr;
}

uint32_t g9Entries(uint16_t ggc) {		// bits 7:6: 2, 4, 8 MB of 8 byte entries (skl-vol02c p.759)
	uint32_t n = (ggc >> 6) & 3;
	return n ? 1u << (17 + n) : 0;
}

G9 *g9Start(const G9Ops *ops, const G9Config *cfg, int *err) {
	int dummy;
	if (!err) err = &dummy;
	*err = G9_EINVAL;
	const G9Chip *chip = cfg ? g9Probe(cfg->device) : nullptr;
	if (!ops || !chip || cfg->entries > (1u << 20)) return nullptr;
	uint64_t base = uint64_t(cfg->border) + GUARD;
	// ring starts need address bits 31:29 zero (skl-vol02c p.781)
	if (base + WINDOW > cfg->entries || base + AT_IMAGES > (1u << 29) / PAGE) return nullptr;
	if (ops->rd(ops->ctx, FW_ACK[0]) == 0xFFFFFFFF) {
		*err = G9_ELOST;
		return nullptr;
	}
	G9 *h = static_cast<G9 *>(ops->heap(ops->ctx, sizeof(G9)));
	*err = G9_ENOMEM;
	if (!h) return nullptr;
	h->ops = *ops;
	h->chip = chip;
	h->step = stepping(chip->family, cfg->revision);
	h->base = uint32_t(base);
	h->keepTables = cfg->keepCacheTables;
	h->clockPolicy = cfg->clock <= G9_CLOCK_HIGH ? cfg->clock : uint8_t(G9_CLOCK_LEAVE);
	h->ringClock = cfg->ringClock;
	h->irqWanted = cfg->interrupts;
	memcpy(h->clockNs, NS_CLOCK, sizeof(NS_CLOCK));
	h->limit = NS_LIMIT;
	for (uint32_t &v : h->loose) v = 0xFFFFFFFF;		// not read yet
	bool ok = dma(h, 1, &h->scratch) && dma(h, 1, &h->hwsp) && dma(h, 1, &h->wa) && dma(h, 1, &h->empty) &&
	          newContext(h, h->golden, SLOT_GOLDEN) && newContext(h, h->kernel, SLOT_KERNEL);
	if (ok) {
		*err = G9_ELOST;
		ok = forceWake(h) && reset(h);		// nothing of ours is visible to the chip yet
		if (ok) {
			gttAll(h);
			readClockLimits(h);
			ok = engineUp(h);
		}
		if (ok) {
			for (uint32_t i = 0; i < 5; i++) h->loose[i] = rd(h, LOOSE_REGS[i]);
			buildSwitchBatch(h);
			h->timestampHz = timestampHz(h);	// once: later the chip may be asleep
			gap(h);		// the reset asks for it before the engine is used again (kbl-vol05 p.135)
			// the reset makes sure the kernel context is out of the engine before its image is replaced
			ok = !h->lost && makeGolden(h) && reset(h) && engineUp(h) && settle(h);
		}
	}
	if (!ok) {
		destroy(h);
		if (!h->lost) forceRelease(h);			// a lost chip isn't written to any more
		ops->unheap(ops->ctx, h, sizeof(G9));
		return nullptr;
	}
	ringTable(h);
	h->worked = false;
	h->stats = G9Stats{};				// counted from here on
	*err = G9_OK;
	return h;
}

int g9Stop(G9 *h) {
	bool asleep = h->asleep;
	destroy(h);
	if (!asleep && !h->lost) forceRelease(h);
	int r = h->lost ? G9_ELOST : G9_OK;
	G9Ops ops = h->ops;
	ops.unheap(ops.ctx, h, sizeof(G9));
	return r;
}

void g9Pump(G9 *h) {
	if (h->lost || h->asleep) return;
	irqLook(h);
	readStatus(h);
	if (h->active) poll(h);
	schedule(h);
	clockUpdate(h);
}

bool g9Idle(const G9 *h) {
	if (h->active) return false;
	for (const G9Client *c : h->clients)
		if (c && c->count && !h->lost) return false;
	return true;
}

bool g9Lost(const G9 *h) { return h->lost; }
void g9SetLimit(G9 *h, uint64_t ns) { h->limit = ns; }
void g9GetStats(const G9 *h, G9Stats *out) {
	*out = h->stats;
	out->interrupts = load(h->irqCount);
}

bool g9Interrupt(G9 *h) {
	if (!load(h->irqArmed) || !irqTake(h)) return false;
	bump(h->irqCount);
	if (bump(h->irqSincePump) > IRQ_UNPUMPED || load(h->irqStuck) > IRQ_STUCK) g9InterruptOff(h);
	return true;
}

// writes the two registers from what was read at arming: no read-modify-write beside the core's own
void g9InterruptOff(G9 *h) {
	store(h->irqDead, 1u);
	uint32_t armed = 1;
	if (!__atomic_compare_exchange_n(&h->irqArmed, &armed, 0u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
	wr(h, GT0_IER, h->irqIerOthers);
	wr(h, GT0_IMR, h->irqImrOthers | GT0_RENDER);
}

void g9GetClock(G9 *h, G9Clock *out) {
	*out = G9Clock{h->low * 50, h->efficient * 50, h->high * 50, h->asked * 50, 0};
	if (h->asleep || h->lost) return;
	uint32_t v = rd(h, CLOCK_NOW);
	if (v != 0xFFFFFFFF) out->runningMHz = ((v >> 23) * 50 + 1) / 3;
}

void g9SetClock(G9 *h, uint32_t policy) {
	if (policy > G9_CLOCK_HIGH) return;
	bool left = h->clockPolicy == G9_CLOCK_LEAVE;
	h->clockPolicy = uint8_t(policy);
	if (h->asleep || h->lost) return;		// g9Wake sets it up
	if (left) clockSetup(h);
	else clockUpdate(h);
}

void g9SetBattery(G9 *h, bool battery) {
	h->battery = battery;
	clockUpdate(h);
}

void g9SetClockTimes(G9 *h, bool battery, uint64_t t1Ns, uint64_t t2Ns) {
	h->clockNs[battery][0] = t1Ns;
	h->clockNs[battery][1] = t2Ns;
	clockUpdate(h);
}

void g9GetInfo(G9 *h, G9Info *out) {
	*out = G9Info{h->sliceMask, h->subsliceMask, h->eus, h->timestampHz, 0};
	if (h->asleep || h->lost) return;
	// two halves: read again if the upper one moved meanwhile
	for (uint32_t i = 0; i < 3; i++) {
		uint32_t hi = rd(h, TIMESTAMP_HI), lo = rd(h, TIMESTAMP_LO);
		if (hi != 0xFFFFFFFF && rd(h, TIMESTAMP_HI) == hi) {
			out->timestamp = (uint64_t(hi & 15) << 32) | lo;
			return;
		}
	}
}

G9Client *g9Open(G9 *h, int *err) {
	int dummy;
	if (!err) err = &dummy;
	if (h->lost) {
		*err = G9_ELOST;
		return nullptr;
	}
	*err = G9_ENOMEM;
	uint32_t n = 0;
	while (n < G9_CLIENTS && h->clients[n]) n++;
	if (n == G9_CLIENTS) return nullptr;
	G9Client *c = static_cast<G9Client *>(h->ops.heap(h->ops.ctx, sizeof(G9Client)));
	if (!c) return nullptr;
	c->top = newTable(h, false);
	if (!c->top || !newContext(h, c->x, SLOT_CLIENT + n)) {
		freeClient(h, c);
		return nullptr;
	}
	copyGolden(h, c->x);
	h->clients[n] = c;
	if (!h->asleep) {				// g9Wake writes the table anew
		gttContext(h, c->x);
		gttCommit(h);
	}
	*err = G9_OK;
	return c;
}

void g9Leave(G9 *h, G9Client *c) {
	if (c->leaving) return;
	c->leaving = true;
	c->leftAt = now(h);
	drop(c);
	if (h->active != c) c->ended = c->seq;
}

int g9TryClose(G9 *h, G9Client *c) {
	g9Leave(h, c);
	g9Pump(h);
	if (h->lost) return G9_ELOST;
	if (h->active == c) return G9_EAGAIN;
	if (!c->closing) {
		c->closing = true;
		if (!h->asleep) {
			gttScratch(h, imageAt(c->x.slot), IMAGE_PAGES);
			gttScratch(h, ringAt(c->x.slot), RING_PAGES);
			gttScratch(h, fenceAt(c->x.slot), 1);
			gttCommit(h);
		}
		askTlb(h);
		c->tlbWant = h->tlbAsked;
	}
	gap(h);
	if (h->lost) return G9_ELOST;
	if (h->tlbDone < c->tlbWant) return G9_EAGAIN;
	for (G9Client *&slot : h->clients)
		if (slot == c) slot = nullptr;
	freeClient(h, c);
	return G9_OK;
}

int g9Map(G9 *h, G9Client *c, uint64_t va, const uint64_t *bus, uint64_t pages, uint32_t flags) {
	if (h->lost) return G9_ELOST;
	if (c->leaving) return G9_EDEAD;
	if (badRange(va, pages) || !bus || (flags & ~uint32_t(G9_MAP_READONLY | G9_MAP_UNCACHED))) return G9_EINVAL;
	for (uint64_t i = 0; i < pages; i++)
		if ((bus[i] & (PAGE - 1)) || bus[i] >= HAW_LIMIT) return G9_EINVAL;
	uint64_t end = va + pages * PAGE;
	bool mapped = false;
	walk(h, c, va, end, false, &mapped);
	if (mapped) return G9_EINVAL;
	// all tables first, so that nothing is half done when memory runs out
	for (uint64_t p = va; p < end; p = (p | 0x1FFFFF) + 1)
		if (!leafFor(h, c, p)) {
			walk(h, c, va, end, false, nullptr);
			gap(h);
			return G9_ENOMEM;
		}
	uint64_t bits = PTE_PRESENT | (flags & G9_MAP_READONLY ? 0 : PTE_WRITE) | (flags & G9_MAP_UNCACHED ? PTE_UNCACHED : PTE_CACHED);
	Table *leaf = nullptr;
	for (uint64_t i = 0; i < pages; i++) {
		uint64_t p = va + i * PAGE;
		if (!i || !index(p, 0)) leaf = leafFor(h, c, p);
		setEntry(h, leaf, index(p, 0), bus[i] | bits);
		leaf->used++;
	}
	barrier(h);
	return G9_OK;
}

int g9TryUnmap(G9 *h, G9Client *c, uint64_t va, uint64_t pages) {
	if (badRange(va, pages)) return G9_EINVAL;
	g9Pump(h);
	if (h->lost) return G9_ELOST;
	if (h->active == c || c->ended < c->seq) return G9_EAGAIN;
	if (walk(h, c, va, va + pages * PAGE, true, nullptr)) c->tlbWant = h->tlbAsked;
	gap(h);
	if (h->lost) return G9_ELOST;
	// removed, then invalidated, then reported
	return h->tlbDone >= c->tlbWant ? G9_OK : G9_EAGAIN;
}

uint32_t g9Room(const G9Client *c) { return QUEUE - c->count; }

int g9Submit(G9 *h, G9Client *c, const G9Batch *b, uint32_t n, uint64_t *seq) {
	if (h->lost) return G9_ELOST;
	if (c->dead || c->leaving) return G9_EDEAD;
	if (!b || !n || n > G9_JOB_BATCHES) return G9_EINVAL;
	for (uint32_t i = 0; i < n; i++)
		if ((b[i].va & 7) || (b[i].bytes & 7) || !b[i].bytes || b[i].va >= (1ull << 48) || b[i].bytes > (1ull << 48) - b[i].va)
			return G9_EINVAL;
	if (n > g9Room(c)) return G9_EAGAIN;
	for (uint32_t i = 0; i < n; i++) c->q[(c->first + c->count++) % QUEUE] = Queued{b[i].va, i == n - 1};
	c->seq++;
	if (seq) *seq = c->seq;
	g9Pump(h);
	return G9_OK;
}

uint64_t g9Ended(const G9Client *c) { return c->ended; }
uint64_t g9Finished(const G9Client *c) { return c->finished; }
bool g9Dead(const G9Client *c) { return c->dead; }

bool g9Sleep(G9 *h) {
	if (h->lost) return false;
	if (h->asleep) return true;
	h->draining = true;
	for (uint32_t i = 0; i < US_SLEEP / STEP_US && h->active && !h->lost; i++) {
		g9Pump(h);
		delay(h, STEP_US);
	}
	if (h->active && !h->lost) abortTurn(h, true);
	h->draining = false;
	if (!h->lost && !reset(h)) lose(h, "the engine did not answer the reset before sleep");
	gap(h);
	if (h->lost) return false;
	clockRest(h);
	forceRelease(h);
	h->asleep = true;
	return true;
}

bool g9Wake(G9 *h) {
	if (h->lost) return false;
	if (!h->asleep) return true;
	h->asleep = false;
	h->worked = false;
	gttAll(h);
	if (!forceWake(h) || !reset(h) || !engineUp(h) || !settle(h)) {
		lose(h, "the engine did not come back after sleep");
		return false;
	}
	ringTable(h);
	g9Pump(h);
	return !h->lost;
}
