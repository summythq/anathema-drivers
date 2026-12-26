// Proofs of the core on a chip, real or simulated. They need only g9.h and a G9Ops: no operating system, so the same code runs in the
// tests, in the vfio program and later in a kext. Output is one line per call: "ok", "FAILED" or "note".
//
// The order goes from harmless to hard, and the first failure stops everything. What the proofs look at besides g9.h they only read:
// a G9Ops between the core and the caller's notes what the core writes, and reads registers and memory next to it. Nothing here writes a
// register or a global entry of its own.
//
// Sources as in g9_regs.h; "DQ n" and "MQ n" are the questions of notes/DRIVER-QUESTIONS.md and notes/MODEL-QUESTIONS.md.
// SPDX-License-Identifier: MIT
#pragma once
#include "g9.h"
#include "g9_regs.h"
#include <stdarg.h>
#include <stdio.h>		// vsnprintf only
#include <string.h>

namespace g9proof {

struct Out {
	void *ctx;
	void (*line)(void *ctx, const char *text);
};

namespace detail {

using namespace g9r;

constexpr uint32_t PAGE = 4096;
constexpr uint64_t BATCH_VA = 0x100000, DATA_VA = 0x200000, FAR_VA = 0x40000000;	// every client uses the same: that is the point
constexpr uint64_t NS_MS = 1000000;
constexpr uint32_t WAIT_MS = 3000;		// longer than the core's job limit of 2 s
constexpr uint32_t HANG_MS = 200;		// the limit while a hang is provoked

// ---- commands of a client's batch (skl-vol02a); all are allowed from a per-process batch (skl-vol06 p.48-51)

struct Cmds {
	uint32_t d[256];
	uint32_t n;
	void dw(uint32_t v) { if (n < 256) d[n++] = v; }
	void three(uint32_t h, uint32_t a, uint64_t va) { dw(h); dw(a); dw(uint32_t(va)); dw(uint32_t(va >> 32)); }
	void store(uint64_t va, uint32_t v) { dw(0x10000002); dw(uint32_t(va)); dw(uint32_t(va >> 32)); dw(v); }	// MI_STORE_DATA_IMM, p.1004
	void load(uint32_t reg, uint64_t va) { three(0x14800002, reg, va); }	// MI_LOAD_REGISTER_MEM
	void save(uint32_t reg, uint64_t va) { three(0x12000002, reg, va); }	// MI_STORE_REGISTER_MEM
	void copy(uint64_t from, uint64_t to) { load(0x2600, from); save(0x2600, to); }	// through CS_GPR 0
	void waitFor(uint64_t va, uint32_t v) { three(0x0E00C002, v, va); }	// MI_SEMAPHORE_WAIT, polling, equal, p.996-998
	void lri(uint32_t reg, uint32_t v) { dw(MI_LOAD_REGISTER_IMM | 1); dw(reg); dw(v); }
	void pipe(uint32_t flags) { dw(PIPE_CONTROL); dw(flags); dw(0); dw(0); dw(0); dw(0); }
	void jump(uint64_t va) { dw(MI_BATCH_BUFFER_START_PPGTT); dw(uint32_t(va)); dw(uint32_t(va >> 32)); }
	void end() {
		dw(MI_BATCH_BUFFER_END);
		if (n & 1) dw(0);		// a batch is a whole number of quadwords (skl-vol03 p.18)
	}
};

// ---- what is read for a dump or a note

struct Reg { uint32_t reg; const char *name; };
// after a hang (FACTS L8), and what says where the engine stands
constexpr Reg DUMP_REGS[] = {
	{0x2030, "ring_tail"}, {0x2034, "ring_head"}, {0x2038, "ring_start"}, {0x203C, "ring_ctl"}, {0x2074, "acthd"}, {0x205C, "acthd_hi"},
	{0x2064, "ipeir"}, {0x2068, "ipehr"}, {0x206C, "instdone"}, {0x2140, "bb_addr"}, {0x2168, "bb_addr_hi"}, {MI_MODE, "mi_mode"},
	{EIR, "eir"}, {0x20B8, "esr"}, {FAULT_REG, "fault"}, {RESET_CTRL, "reset_ctrl"}, {EXECLIST_STATUS, "execlist_status"},
	{0x2238, "execlist_context"}, {CSB_PTR, "csb_ptr"}, {0x7100, "instdone_sc"}, {0xE160, "instdone_sampler"}, {0xE164, "instdone_row"},
};
constexpr uint32_t DUMPS = sizeof(DUMP_REGS) / sizeof(DUMP_REGS[0]);
// registers the core writes itself, read before and after a reset (DQ 6, MQ 4)
constexpr Reg KEPT_REGS[] = {
	{HWS_PGA, "hws_pga"}, {GFX_MODE, "gfx_mode"}, {HWSTAM, "hwstam"}, {IMR, "imr"}, {EMR, "emr"}, {0x20D4, "20d4"}, {0x20E0, "20e0"},
	{FORCE_TO_NONPRIV, "nonpriv0"}, {L3SQCREG4, "l3sqcreg4"}, {0x2B00, "2b00"}, {0x91B8, "91b8"}, {0x7004, "7004"}, {0x7300, "7300"},
	{0xE4F0, "e4f0"}, {0x0D00, "0d00"}, {0x4090, "4090"}, {PAT_LO, "pat_lo"},
	// asked for by the model's writer (MODEL-QUESTIONS, next run)
	{0x2580, "2580"}, {0x7014, "7014"}, {0x7304, "7304"}, {0x7034, "7034"}, {0xE100, "e100"}, {0xE180, "e180"}, {0xE184, "e184"},
	{0xE188, "e188"}, {0xE194, "e194"}, {0x20C0, "20c0"}, {0xC800, "c800"}, {0xB020, "b020"}, {0x24D4, "np1"}, {0x24D8, "np2"},
	{0x24DC, "np3"}, {0x24E0, "np4"}, {0x24E4, "np5"}, {0x24E8, "np6"}, {0x24EC, "np7"}, {0x24F0, "np8"}, {0x24F4, "np9"},
	{0x24F8, "np10"}, {0x24FC, "np11"},
};
constexpr uint32_t KEPT = sizeof(KEPT_REGS) / sizeof(KEPT_REGS[0]);
// read by a client's own batch: what its context holds (DQ 12, DQ 14)
constexpr uint32_t CTX_SEEN[] = {0x2580, 0x7004, 0x7014, 0x7300, 0x7304, 0x20C8, 0x7034, 0xB118, 0xE100, 0xE180, 0xE184, 0xE188,
                                 0xE194, 0xE4F0, 0x2B00, 0x91B8};
constexpr uint32_t SEEN = sizeof(CTX_SEEN) / sizeof(CTX_SEEN[0]);
// read before the core's first write of anything but force wake, at a start and after a sleep
constexpr Reg EARLY_REGS[] = {
	{CSB_PTR, "23a0"}, {0x7004, "7004"}, {0x7300, "7300"}, {0xE4F0, "e4f0"}, {L3SQCREG4, "b118"}, {GFX_MODE, "gfx_mode"},
	{0x24D0, "np0"}, {0x24D4, "np1"}, {0x24D8, "np2"}, {0x24DC, "np3"}, {0x24E0, "np4"}, {0x24E4, "np5"}, {0x24E8, "np6"},
	{0x24EC, "np7"}, {0x24F0, "np8"}, {0x24F4, "np9"}, {0x24F8, "np10"}, {0x24FC, "np11"},
};
constexpr uint32_t EARLY = sizeof(EARLY_REGS) / sizeof(EARLY_REGS[0]);

// A client's own registers: one bit of each is turned, chosen so that an idle 3D pipeline doesn't care.
// 7004h bit 12: HiZ eviction policy (skl-vol02c, CACHE_MODE_1). 7008h bit 15: EU local thread checking (GT_MODE), no threads run.
// 7014h bit 8: no page; the core itself sets it on some chips and leaves it on others (FACTS L15). 20D8h: no volume here
// describes it, so it is only read. 7034h: a whole value: URB 256 KB, the rest 512 KB, no SLM (skl-vol07 p.746-747, configuration 4).
struct Own { uint32_t reg, bit; };
constexpr Own OWN_REGS[] = {{0x20D8, 32}, {0x7004, 12}, {0x7008, 15}, {0x7014, 8}, {0x7034, 32}};
constexpr uint32_t OWN = sizeof(OWN_REGS) / sizeof(OWN_REGS[0]);
constexpr uint32_t OWN_L3 = 0x80000040;

struct Dump {
	bool valid, hasStatus;
	uint32_t reg[DUMPS];
	uint32_t status[HWSP_CSB_LAST - HWSP_CSB + 1];
};

struct ResetSeen {
	uint32_t count;
	uint32_t before[KEPT], after[KEPT];
	uint32_t csb, ready, faultBefore, faultAfter;
	uint64_t at, ns;
	uint64_t askedAt, readyNs, gdrstAt, gdrstNs;	// ready for reset, and the engine's reset itself
};

// The G9Ops the core is given: it passes everything on, and looks.
struct Trace {
	G9Ops in, ops;
	struct { uint8_t *cpu; const uint64_t *bus; uint32_t pages; } mem[256];
	uint32_t entries;				// of the global table
	uint32_t port[4], portN;
	uint32_t lrca, armedTail, armedControl;		// the first element of the last submission
	uint32_t submits, dumpedAt;
	uint32_t tailOf[8], tails[8], wraps;
	uint64_t tlbAt, tlbNs, wakeAt, wakeNs;
	Dump beforeReset, atRelease;
	ResetSeen reset;

	uint32_t rd(uint32_t r) { return in.rd(in.ctx, r); }

	uint8_t *cpuOf(uint64_t bus) {
		for (auto &m : mem)
			if (m.cpu)
				for (uint32_t i = 0; i < m.pages; i++)
					if (m.bus[i] == (bus & ~uint64_t(PAGE - 1))) return m.cpu + size_t(i) * PAGE;
		return nullptr;
	}
	// memory behind a global address, found through the table as the chip finds it
	uint8_t *global(uint32_t address) {
		if (address / PAGE >= entries) return nullptr;	// a chip that answers nonsense
		uint64_t pte = in.rdPte(in.ctx, address / PAGE);
		return (pte & PTE_PRESENT) ? cpuOf(pte & 0x7FFFFFF000ull) : nullptr;	// bits 38:12 (skl-vol05 p.89)
	}

	void dump(Dump &d) {
		d.valid = true;
		for (uint32_t i = 0; i < DUMPS; i++) d.reg[i] = rd(DUMP_REGS[i].reg);
		const uint8_t *p = global(rd(HWS_PGA));
		d.hasStatus = p != nullptr;
		if (!p) return;
		in.flush(in.ctx, p + HWSP_CSB * 4, sizeof(d.status));
		memcpy(d.status, p + HWSP_CSB * 4, sizeof(d.status));
	}

	uint32_t early[EARLY];
	bool earlySeen;
	uint32_t firstLrca, firstTail;			// of the very first submission: the context all images copy

	void submitted() {
		submits++;
		lrca = port[3] & ~(PAGE - 1);			// element 0 low is the last write (skl-vol02c p.639-640)
		const uint8_t *p = global(lrca + PAGE);		// the ring context is the image's second page
		if (!p) return;
		const uint32_t *r = reinterpret_cast<const uint32_t *>(p);
		armedControl = r[CTX_CONTROL];
		armedTail = r[CTX_TAIL];
		if (!firstLrca) {
			firstLrca = lrca;
			firstTail = armedTail;
		}
		for (uint32_t i = 0; i < 8; i++) {
			if (tailOf[i] && tailOf[i] != lrca) continue;
			if (tailOf[i] && armedTail < tails[i]) wraps++;
			tailOf[i] = lrca;
			tails[i] = armedTail;
			break;
		}
	}

	void wr(uint32_t r, uint32_t v) {
		// force wake is held by the first write of anything else, except the global table's flush, which needs none (g9Wake)
		bool wake = r == FW_REQ[0] || r == FW_REQ[1] || r == FW_REQ[2] || r == GFX_FLSH_CNT;
		if (!wake && !earlySeen) {
			earlySeen = true;
			for (uint32_t i = 0; i < EARLY; i++) early[i] = rd(EARLY_REGS[i].reg);
		}
		if (r == RESET_CTRL && v == RESET_REQUEST) reset.askedAt = in.now(in.ctx);
		if (r == GDRST && !reset.gdrstAt) reset.gdrstAt = in.now(in.ctx);
		if (r == MI_MODE && (v & MI_MODE_STOP_BIT)) {		// the first step of every reset (FACTS L6)
			if (submits != dumpedAt) {
				dumpedAt = submits;
				dump(beforeReset);
			}
			for (uint32_t i = 0; i < KEPT; i++) reset.before[i] = rd(KEPT_REGS[i].reg);
			reset.faultBefore = rd(FAULT_REG);
			reset.at = in.now(in.ctx);
		}
		if (r == FW_REQ[0] && v == FW_CLEAR) dump(atRelease);	// last chance: the registers go after this
		if (r == TLB_CTRL) tlbAt = in.now(in.ctx);
		if (r == FW_REQ[2] && v == FW_SET) wakeAt = in.now(in.ctx);
		in.wr(in.ctx, r, v);
		if (r == RESET_CTRL && v == RESET_RELEASE) {		// after the engine's reset, before the core writes anything again
			reset.count++;
			reset.ns = in.now(in.ctx) - reset.at;
			reset.ready = rd(RESET_CTRL);
			reset.csb = rd(CSB_PTR);
			reset.faultAfter = rd(FAULT_REG);
			for (uint32_t i = 0; i < KEPT; i++) reset.after[i] = rd(KEPT_REGS[i].reg);
		}
		if (r >= ELSP && r < ELSP + 4) {
			port[portN++ & 3] = v;
			if (!(portN & 3)) submitted();
		}
	}

	static Trace *of(void *c) { return static_cast<Trace *>(c); }
	static uint32_t sRd(void *c, uint32_t r) {
		Trace *t = of(c);
		uint32_t v = t->rd(r);
		ResetSeen &s = t->reset;
		if (r == RESET_CTRL && s.askedAt && (v & RESET_READY)) { s.readyNs = t->in.now(t->in.ctx) - s.askedAt; s.askedAt = 0; }
		if (r == GDRST && s.gdrstAt && !(v & GDRST_RENDER)) { s.gdrstNs = t->in.now(t->in.ctx) - s.gdrstAt; s.gdrstAt = 0; }
		if (r == TLB_CTRL && t->tlbAt && !(v & 1)) { t->tlbNs = t->in.now(t->in.ctx) - t->tlbAt; t->tlbAt = 0; }
		if (r == FW_ACK[2] && t->wakeAt && (v & 1)) { t->wakeNs = t->in.now(t->in.ctx) - t->wakeAt; t->wakeAt = 0; }
		return v;
	}
	static void sWr(void *c, uint32_t r, uint32_t v) { of(c)->wr(r, v); }
	static uint64_t sRdPte(void *c, uint32_t e) { return of(c)->in.rdPte(of(c)->in.ctx, e); }
	static void sWrPte(void *c, uint32_t e, uint64_t v) { of(c)->in.wrPte(of(c)->in.ctx, e, v); }
	static uint64_t sNow(void *c) { return of(c)->in.now(of(c)->in.ctx); }
	static void sDelay(void *c, uint32_t us) { of(c)->in.delay(of(c)->in.ctx, us); }
	static void sBarrier(void *c) { of(c)->in.barrier(of(c)->in.ctx); }
	static void sFlush(void *c, const void *p, size_t n) { of(c)->in.flush(of(c)->in.ctx, p, n); }
	static bool sAlloc(void *c, uint32_t pages, G9Mem *out) {
		Trace *t = of(c);
		if (!t->in.alloc(t->in.ctx, pages, out)) return false;
		for (auto &m : t->mem)
			if (!m.cpu) { m.cpu = static_cast<uint8_t *>(out->cpu); m.bus = out->bus; m.pages = pages; break; }
		return true;
	}
	static void sFree(void *c, G9Mem *mm) {
		Trace *t = of(c);
		for (auto &m : t->mem)
			if (m.cpu == mm->cpu) m.cpu = nullptr;
		t->in.free(t->in.ctx, mm);
	}
	static void *sHeap(void *c, size_t n) { return of(c)->in.heap(of(c)->in.ctx, n); }
	static void sUnheap(void *c, void *p, size_t n) { of(c)->in.unheap(of(c)->in.ctx, p, n); }
	static void sLog(void *c, const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
		char s[240];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(s, sizeof(s), fmt, ap);
		va_end(ap);
		for (char *p = s; *p; p++)
			if (*p == '\n') *p = p[1] ? ' ' : 0;
		of(c)->in.log(of(c)->in.ctx, "%s", s);
	}
	void init(const G9Ops &real) {
		in = real;
		ops = {this, sRd, sWr, sRdPte, sWrPte, sNow, sDelay, sBarrier, sFlush, sAlloc, sFree, sHeap, sUnheap, sLog};
	}
};

// A buffer of one client: a canary page, the pages the client gets, another canary page
struct Buf {
	G9Mem m;
	uint32_t pages;			// without the canaries
	uint32_t *cpu() const { return static_cast<uint32_t *>(m.cpu) + PAGE / 4; }
	const uint64_t *bus() const { return m.bus + 1; }
};

struct Cl {
	G9Client *c;
	Buf *batch, *data;		// batch: two pages, as the chip reads past a batch's end (skl-vol02a p.926)
	uint32_t at;			// where the next batch goes
	uint64_t seq;
};

enum Wait { DONE, DEAD, LOST, TIMEOUT };

struct Proofs {
	Trace trace;
	G9Config cfg;
	Out out;
	G9 *h;
	Buf bufs[48];
	uint32_t nbufs;
	bool gone;					// the core gave the engine up
	char why[200];
	// The batch being written: too large for a kernel stack, and one is enough, as each is submitted before the next is begun
	Cmds scratch;
	Cmds &fresh() {
		scratch.n = 0;
		return scratch;
	}

	// ---- output

	void line(const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4))) {
		char s[256];
		int n = snprintf(s, sizeof(s), "%-8s", tag);
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(s + n, sizeof(s) - size_t(n), fmt, ap);
		va_end(ap);
		out.line(out.ctx, s);
	}
	bool fail(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
		va_list ap;
		va_start(ap, fmt);
		if (!why[0]) vsnprintf(why, sizeof(why), fmt, ap);
		va_end(ap);
		return false;
	}

	// ---- small things

	uint64_t now() { return trace.in.now(trace.in.ctx); }
	void delay(uint32_t us) { trace.in.delay(trace.in.ctx, us); }
	void flush(const void *p, size_t n) { trace.in.flush(trace.in.ctx, p, n); }
	uint64_t us(uint64_t since) { return (now() - since) / 1000; }
	G9Stats stats() {
		G9Stats s{};
		g9GetStats(h, &s);
		return s;
	}
	uint32_t read(Buf *b, uint32_t i) {
		flush(b->cpu() + i, 4);
		return *static_cast<const volatile uint32_t *>(b->cpu() + i);
	}
	void write(Buf *b, uint32_t i, uint32_t v) {
		b->cpu()[i] = v;
		flush(b->cpu() + i, 4);
		trace.in.barrier(trace.in.ctx);
	}
	bool expect(Buf *b, uint32_t i, uint32_t v, const char *what) {
		uint32_t got = read(b, i);
		if (got != v) return fail("%s: dword %u reads %08x, expected %08x", what, i, got, v);
		return true;
	}

	// ---- buffers and canaries

	static uint32_t canary(uint32_t buf, uint32_t i) { return 0xC5A00000u ^ (buf << 16) ^ i; }
	Buf *buffer(uint32_t pages) {
		if (nbufs == 48) { fail("out of buffers"); return nullptr; }
		Buf *b = &bufs[nbufs];
		if (!trace.in.alloc(trace.in.ctx, pages + 2, &b->m)) { fail("no DMA memory for a buffer"); return nullptr; }
		b->pages = pages;
		uint32_t *p = static_cast<uint32_t *>(b->m.cpu);
		for (uint32_t i = 0; i < PAGE / 4; i++) p[i] = p[(pages + 1) * PAGE / 4 + i] = canary(nbufs, i);
		flush(p, size_t(pages + 2) * PAGE);
		nbufs++;
		return b;
	}
	bool canaries() {
		for (uint32_t n = 0; n < nbufs; n++) {
			const uint32_t *p = static_cast<const uint32_t *>(bufs[n].m.cpu);
			for (uint32_t side = 0; side < 2; side++) {
				const uint32_t *q = p + (side ? (bufs[n].pages + 1) * PAGE / 4 : 0);
				flush(q, PAGE);
				for (uint32_t i = 0; i < PAGE / 4; i++)
					if (q[i] != canary(n, i))
						return fail("canary page %s buffer %u changed: dword %u reads %08x", side ? "behind" : "before", n, i, q[i]);
			}
		}
		return true;
	}

	// ---- clients

	bool map(Cl &c, uint64_t va, Buf *b, uint32_t flags = 0) {
		int r = g9Map(h, c.c, va, b->bus(), b->pages, flags);
		if (r != G9_OK) return fail("g9Map at %llx: %d", static_cast<unsigned long long>(va), r);
		return true;
	}
	bool unmap(Cl &c, uint64_t va, uint64_t pages) {
		uint64_t t = now();
		int r;
		for (uint32_t i = 0; (r = g9TryUnmap(h, c.c, va, pages)) == G9_EAGAIN && i < 100000 && now() - t < 3000 * NS_MS; i++) delay(20);
		if (r != G9_OK) return fail("g9TryUnmap at %llx: %d", static_cast<unsigned long long>(va), r);
		return true;
	}
	bool open(Cl &c) {
		c = Cl{};
		int err = 0;
		c.c = g9Open(h, &err);
		if (!c.c) return fail("g9Open: %d", err);
		return (c.batch = buffer(2)) && (c.data = buffer(1)) && map(c, BATCH_VA, c.batch) && map(c, DATA_VA, c.data);
	}
	bool close(Cl &c) {
		uint64_t t = now();
		int r;
		for (uint32_t i = 0; (r = g9TryClose(h, c.c)) == G9_EAGAIN && i < 100000 && now() - t < 3000 * NS_MS; i++) delay(20);
		if (r != G9_OK) return fail("g9TryClose: %d", r);
		return true;
	}
	// writes the commands into the client's batch pages (the first one; 64 byte steps)
	G9Batch batch(Cl &c, const Cmds &k) {
		uint32_t bytes = k.n * 4, at = c.at;
		if (at + bytes > PAGE) at = 0;
		c.at = (at + bytes + 63) & ~63u;
		uint32_t *p = c.batch->cpu() + at / 4;
		memcpy(p, k.d, bytes);
		flush(p, bytes);
		return G9Batch{BATCH_VA + at, bytes};
	}
	bool submit(Cl &c, const G9Batch *b, uint32_t n) {
		int r = g9Submit(h, c.c, b, n, &c.seq);
		if (r != G9_OK) return fail("g9Submit: %d", r);
		return true;
	}
	bool submit(Cl &c, const Cmds &k) {
		G9Batch b = batch(c, k);
		return submit(c, &b, 1);
	}
	Wait wait(Cl &c, uint32_t ms = WAIT_MS) {
		uint64_t t = now();
		for (uint32_t i = 0;; i++) {
			g9Pump(h);
			if (g9Finished(c.c) >= c.seq) return DONE;
			if (g9Lost(h)) return LOST;
			if (g9Dead(c.c)) return DEAD;
			if (now() - t > ms * NS_MS || i > ms * 1000) return TIMEOUT;	// the count ends it even if the clock stands
			delay(20);
		}
	}
	bool finished(Cl &c, const char *what) {
		static const char *const names[] = {"finished", "the client was ended as hung", "the core gave the engine up",
		                                    "neither finished nor ended in 3 s"};
		Wait w = wait(c);
		if (w != DONE) return fail("%s: %s", what, names[w]);
		return true;
	}
	bool idle() {
		uint64_t t = now();
		for (uint32_t i = 0; !g9Idle(h); i++) {
			g9Pump(h);
			if (now() - t > WAIT_MS * NS_MS || i > WAIT_MS * 1000) return fail("the core does not get idle");
			delay(5);
		}
		return true;
	}

	// ---- dumps and notes

	void printDump(const char *title, const Dump &d) {
		if (!d.valid) return;
		line("note", "-- %s", title);
		char s[220];
		int n = 0;
		for (uint32_t i = 0; i < DUMPS; i++) {
			n += snprintf(s + n, sizeof(s) - size_t(n), " %s=%08x", DUMP_REGS[i].name, d.reg[i]);
			if (n > 140 || i == DUMPS - 1) {
				line("note", "  %s", s);
				n = 0;
			}
		}
		if (!d.hasStatus) return;
		for (uint32_t i = 0; i < CSB_ENTRIES; i++)
			line("note", "  status entry %u: reason %08x context %08x", i, d.status[2 * i], d.status[2 * i + 1]);
		line("note", "  status last written %08x (skl-vol02d p.281-285)", d.status[HWSP_CSB_LAST - HWSP_CSB]);
	}
	void fuses() {		// skl-vol02c p.423-428
		line("note", "fuses: 911c=%08x 9120=%08x 9134=%08x 9138=%08x 913c=%08x", trace.rd(0x911C), trace.rd(FUSE2), trace.rd(0x9134),
		     trace.rd(0x9138), trace.rd(0x913C));
	}
	void resetNote(const char *when) {
		const ResetSeen &r = trace.reset;
		line("note", "[DQ 6, MQ 4] reset %s: %llu us; reset_ctrl after release %08x (ready %s) (FACTS L6)", when,
		     static_cast<unsigned long long>(r.ns / 1000), r.ready, r.ready & RESET_READY ? "stays" : "drops");
		line("note", "[MQ 5] context status pointer after that reset, before the core writes it: %08x (FACTS L3)", r.csb);
		line("note", "[DQ 9] fault register around that reset: before %08x, after %08x, now %08x", r.faultBefore, r.faultAfter,
		     trace.rd(FAULT_REG));
		line("note", "ready for reset after %llu us, the engine reset %llu us after it was written",
		     static_cast<unsigned long long>(r.readyNs / 1000), static_cast<unsigned long long>(r.gdrstNs / 1000));
		char s[220];
		int n = 0;
		for (uint32_t i = 0; i < KEPT; i++) {
			if (r.before[i] == r.after[i]) n += snprintf(s + n, sizeof(s) - size_t(n), " %s=%x", KEPT_REGS[i].name, r.after[i]);
			if (n > 140 || (n && i == KEPT - 1)) {
				line("note", "[DQ 5, DQ 6, MQ 4, MQ 11] across that reset, same:%s", s);
				n = 0;
			}
		}
		for (uint32_t i = 0; i < KEPT; i++)
			if (r.before[i] != r.after[i])
				line("note", "[DQ 5, DQ 6, MQ 4] %s was %08x, is %08x after the reset", KEPT_REGS[i].name, r.before[i], r.after[i]);
	}
	uint64_t hashImage(const uint8_t *p) {
		flush(p, size_t(IMAGE_PAGES) * PAGE);
		const volatile uint32_t *d = reinterpret_cast<const uint32_t *>(p);
		uint64_t x = 1469598103934665603ull;
		for (uint32_t i = 0; i < IMAGE_PAGES * PAGE / 4; i++) x = (x ^ d[i]) * 1099511628211ull;
		return x;
	}
	// the image of the client that ran last, once the core says the engine is idle
	void imageNotes() {
		const uint8_t *p = trace.global(trace.lrca);
		if (!p) { line("note", "[MQ 1, MQ 2] the saved image was not found"); return; }
		uint64_t first = hashImage(p);
		const uint32_t *d = reinterpret_cast<const uint32_t *>(p), *r = d + PAGE / 4;
		line("note", "[MQ 2] context control: given %08x, saved %08x (FACTS L1)", trace.armedControl, r[CTX_CONTROL]);
		line("note", "[MQ 1, DQ 4] ring: tail given %08x, saved head %08x tail %08x", trace.armedTail, r[CTX_HEAD], r[CTX_TAIL]);
		line("note", "[FACTS L1] saved image: dword 54h %08x, 55h %08x (MI_MODE expected there)", r[CTX_MI_MODE_REG],
		     r[CTX_MI_MODE_REG + 1]);
		uint32_t last = 0;
		for (uint32_t i = 0; i < IMAGE_PAGES * PAGE / 4; i++)
			if (d[i]) last = i;
		line("note", "[MQ 7] highest dword of the image not zero: %05x of %05x (status page first)", last, IMAGE_PAGES * PAGE / 4);
		uint32_t set = 0;
		for (uint32_t i = 16; i < 28; i++) set += d[i] != 0;
		uint32_t which = 0;
		for (uint32_t i = 0; i < 12; i++) which |= uint32_t(d[16 + i] != 0) << i;
		line("note", "[MQ 7] status page of the context, dwords 16-27: %u of 12 not zero (bit n: dword 16+n: %03x)", set, which);
		char s[220];
		int n = 0;
		for (uint32_t k = 0; k < SEEN && n < 180; k++) {
			uint32_t at = 0;
			for (uint32_t i = 1; i < (IMAGE_PAGES - 1) * PAGE / 4 && !at; i++)
				if (r[i] == CTX_SEEN[k]) at = i;
			if (at) n += snprintf(s + n, sizeof(s) - size_t(n), " %x@%x", CTX_SEEN[k], at);
		}
		line("note", "[MQ 6, DQ 12] register offsets found in the saved image (register@dword):%s", n ? s : " none");
		delay(5000);
		line("note", "[DQ 4] image %s in the 5 ms after the core saw the engine idle", hashImage(p) == first ? "did not change" : "CHANGED");
	}
	// what a client's own batch reads of its registers
	bool registers(Cl &c, uint32_t *got) {
		Cmds &k = fresh();
		for (uint32_t i = 0; i < SEEN; i++) k.save(CTX_SEEN[i], DATA_VA + 0x800 + 4 * i);
		k.end();
		if (!submit(c, k) || !finished(c, "reading registers from a batch")) return false;
		for (uint32_t i = 0; i < SEEN; i++) got[i] = read(c.data, 0x200 + i);
		return true;
	}

	void earlyNote(const char *when) {
		if (!trace.earlySeen) return;
		char s[220];
		int n = 0;
		for (uint32_t i = 0; i < EARLY; i++) {
			n += snprintf(s + n, sizeof(s) - size_t(n), " %s=%08x", EARLY_REGS[i].name, trace.early[i]);
			if (n > 130 || i == EARLY - 1) {
				line("note", "%s, before the core wrote anything:%s", when, s);
				n = 0;
			}
		}
	}
	// the first context's image after its save, the fuses as the core gives them, and how the timestamp moves
	void startNotes() {
		const uint8_t *p = trace.global(trace.firstLrca);
		if (p) {
			flush(p, 2 * PAGE);
			const uint32_t *r = reinterpret_cast<const uint32_t *>(p + PAGE);
			line("note", "first context after its save: dword 3 %08x, dword 7 %08x (tail given %08x, tail register now %08x)", r[CTX_CONTROL],
			     r[CTX_TAIL], trace.firstTail, trace.rd(0x2030));
		}
		G9Info a{}, b{};
		g9GetInfo(h, &a);
		uint64_t t = now();
		delay(10000);
		g9GetInfo(h, &b);
		uint64_t took = us(t);			// next to the reading: writing a line can take milliseconds
		uint64_t moved = (b.timestamp - a.timestamp) & ((1ull << 36) - 1);
		line("note", "slices %x, subslices %x, %u EUs; timestamp %llu Hz by the core", a.sliceMask, a.subsliceMask, a.eus,
		     static_cast<unsigned long long>(a.timestampHz));
		uint64_t measured = took ? moved * 1000000 / took : 0, said = a.timestampHz;
		line("note", "[L17] the timestamp moved %llu in %llu us", static_cast<unsigned long long>(moved), static_cast<unsigned long long>(took));
		if ((measured > said ? measured - said : said - measured) * 20 > said)
			line("note", "[L17] the timestamp's frequency: %llu Hz by the registers, %llu Hz measured", static_cast<unsigned long long>(said),
			     static_cast<unsigned long long>(measured));
	}

	// what one client writes into its registers stays in its own context
	bool ownRead(Cl &c, Cmds &k, uint32_t slot) {
		for (uint32_t i = 0; i < OWN; i++) k.save(OWN_REGS[i].reg, DATA_VA + 0x900 + 4 * (slot * OWN + i));
		k.end();
		return submit(c, k) && finished(c, "a client's own registers");
	}
	uint32_t ownValue(Cl &c, uint32_t slot, uint32_t i) { return read(c.data, 0x240 + slot * OWN + i); }
	bool ownRegisters() {
		Cl a, b;
		if (!open(a) || !open(b)) return false;
		Cmds &before = fresh();
		if (!ownRead(b, before, 0)) return false;
		Cmds &w = fresh();
		// the pipeline is idle and flushed before L3 and cache modes change (skl-vol07 p.747-749)
		w.pipe(PC_CS_STALL | PC_DC_FLUSH | PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_INSTR_INV | PC_TEXTURE_INV | PC_CONST_INV | PC_STATE_INV);
		w.pipe(PC_CS_STALL | PC_DC_FLUSH);
		uint32_t wrote[OWN];
		for (uint32_t i = 0; i < OWN; i++) {
			uint32_t def = ownValue(b, 0, i), bit = OWN_REGS[i].bit;
			wrote[i] = def;
			if (OWN_REGS[i].reg == 0x7034) {
				wrote[i] = OWN_L3;
				w.lri(0x7034, OWN_L3);
			} else if (bit < 16) {
				wrote[i] = def ^ (1u << bit);
				w.lri(OWN_REGS[i].reg, (1u << (16 + bit)) | (wrote[i] & (1u << bit)));
			}
		}
		if (!ownRead(a, w, 1)) return false;				// in the same job
		if (!ownRead(b, fresh(), 2) || !ownRead(a, fresh(), 3)) return false;
		for (uint32_t i = 0; i < OWN; i++) {
			uint32_t reg = OWN_REGS[i].reg, def = ownValue(b, 0, i), seen = ownValue(b, 2, i);
			line("note", "[D10] %04x: default %08x, written %08x, read in that job %08x, in a later one %08x, by another client %08x", reg, def,
			     wrote[i], ownValue(a, 1, i), ownValue(a, 3, i), seen);
			if (seen != def) return fail("register %04x: another client reads %08x, its default is %08x", reg, seen, def);
		}
		return close(a) && close(b);
	}

	bool sleepWake() {
		Cl a;
		if (!open(a)) return false;
		if (!g9Sleep(h)) return fail("g9Sleep: lost");
		trace.earlySeen = false;
		uint64_t t = now();
		if (!g9Wake(h)) return fail("g9Wake: lost");
		line("note", "g9Wake took %llu us; force wake with the chip warm answered in %llu us", static_cast<unsigned long long>(us(t)),
		     static_cast<unsigned long long>(trace.wakeNs / 1000));
		earlyNote("after a sleep");
		Cmds &k = fresh();
		k.store(DATA_VA, 0x51EE9);
		k.end();
		if (!submit(a, k) || !finished(a, "a store after a sleep") || !expect(a.data, 0, 0x51EE9, "a store after a sleep")) return false;
		return close(a);
	}

	// ---- the cache tables (SPEC D14)

	static constexpr uint32_t TABLE_REGS = MOCS_LLC_ENTRIES + MOCS_L3_REGS;
	static uint32_t tableReg(uint32_t i) { return i < MOCS_LLC_ENTRIES ? MOCS_LLC + 4 * i : MOCS_L3 + 4 * (i - MOCS_LLC_ENTRIES); }
	static uint32_t tableValue(uint32_t i) { return i < MOCS_LLC_ENTRIES ? mocsLlc(i) : mocsL3Reg(i - MOCS_LLC_ENTRIES); }
	// as the registers read now, and as a batch of this client reads them
	bool tables(Cl &c, const char *when) {
		for (uint32_t at = 0; at < TABLE_REGS; at += 48) {		// a batch holds that many reads
			Cmds &k = fresh();
			for (uint32_t i = at; i < at + 48; i++) k.save(tableReg(i), DATA_VA + 0xA00 + 4 * i);
			k.end();
			if (!submit(c, k) || !finished(c, "reading the cache tables from a batch")) return false;
		}
		for (uint32_t i = 0; i < TABLE_REGS; i++) {
			uint32_t here = trace.rd(tableReg(i)), there = read(c.data, 0x280 + i), want = tableValue(i);
			// what is the chip's own is only noted
			uint32_t mask = i < MOCS_LLC_ENTRIES ? (i < MOCS_LLC_SET ? 0xFFFFFFFF : 0)
			                                     : (tableReg(i) == MOCS_L3_LAST ? 0x0000FFFF : 0xFFFFFFFF);
			if (cfg.keepCacheTables) continue;
			if ((here ^ want) & mask) return fail("%s: register %04x reads %08x, written %08x", when, tableReg(i), here, want);
			if ((there ^ want) & mask) return fail("%s: a client's context has %08x in register %04x, not %08x", when, there, tableReg(i), want);
		}
		line("note", "[D14] %s%s: c800 %08x %08x %08x %08x, b020 %08x %08x; a client's l3cntlreg (7034) reads in the register %08x", when,
		     cfg.keepCacheTables ? " (left alone)" : "", read(c.data, 0x280), read(c.data, 0x281), read(c.data, 0x282), read(c.data, 0x283),
		     read(c.data, 0x280 + MOCS_LLC_ENTRIES), read(c.data, 0x281 + MOCS_LLC_ENTRIES), trace.rd(0x7034));
		constexpr uint32_t LLC = MOCS_LLC_SET, L3 = MOCS_LLC_ENTRIES + MOCS_L3_REGS - 1;
		line("note", "[D14] %s, reserved entries: c800[62] %08x, [63] %08x, b09c %08x; in a client's context %08x %08x %08x", when,
		     trace.rd(tableReg(LLC)), trace.rd(tableReg(LLC + 1)), trace.rd(tableReg(L3)), read(c.data, 0x280 + LLC),
		     read(c.data, 0x281 + LLC), read(c.data, 0x280 + L3));
		return true;
	}
	bool cacheTables() {
		Cl a, b;
		if (!open(a) || !open(b) || !tables(a, "before a hang")) return false;
		Cmds &l3 = fresh();
		l3.save(0x7034, DATA_VA + 0x800);
		l3.end();
		if (!submit(a, l3) || !finished(a, "reading 7034h")) return false;
		line("note", "[D14] a client's batch reads 7034 = %08x", read(a.data, 0x200));
		g9SetLimit(h, HANG_MS * NS_MS);
		Cmds &loop = fresh();
		uint32_t at = b.at;
		loop.jump(BATCH_VA + at);				// to itself, for ever
		loop.dw(0);
		if (!submit(b, loop)) return false;
		if (wait(b) != DEAD) {
			write(b.batch, at / 4, MI_BATCH_BUFFER_END);
			return fail("an endless batch was not ended");
		}
		g9SetLimit(h, 2000 * NS_MS);
		if (!tables(a, "after a hang's reset")) return false;
		return close(a) && close(b);
	}

	// ---- the render clock and what may slow the engine down

	// registers that HARDWARE 17.7 names; only read. The expectation is what the core or the chip's reset leaves there
	void speedNotes() {
		struct Slow { uint32_t reg; const char *what; };
		static const Slow slow[] = {
			{PAT_LO, "private PAT 0-3, written: 00030907"}, {PAT_HI, "private PAT 4-7, written: 3b2b1b0b"},
			{0x7034, "L3 ways; 0 at reset, 60000060 seen by a client"}, {0x4A30, "bit 31: colour and Z TLB requests; 0200fe00 at reset"},
			{0xB004, "bit 7 set by us; bit 30 0 = L3 bank hashing on"}, {MOCS_LLC, "cache table entry 0: 00000001"},
			{MOCS_LLC + 36, "cache table entry 9: 00000001"}, {MOCS_L3, "L3 cache table entries 0, 1: 00300010"},
			{0x7008, "subslice hashing; 0 at reset"}, {0x9008, "IDI control; 00000181 at reset"},
			{0xB100, "L3 credits; 00810000 documented"},
		};
		for (const Slow &s : slow) line("note", "[17.7] %04x = %08x (%s)", s.reg, trace.rd(s.reg), s.what);
	}
	G9Clock clock() {
		G9Clock c{};
		g9GetClock(h, &c);
		return c;
	}
	void clockNote(const char *when) {
		G9Clock c = clock();
		line("note", "[D16] %s: asked %u MHz, running %u MHz", when, c.askedMHz, c.runningMHz);
	}
	// whether the running clock comes to what was asked within 100 ms; the power controller has the last word
	void follows(uint32_t policy, const char *what) {
		g9SetClock(h, policy);
		uint64_t t = now();
		uint32_t i = 0;
		G9Clock c = clock();
		while (c.runningMHz != c.askedMHz && now() - t < 100 * NS_MS && i++ < 1000) {
			delay(100);
			c = clock();
		}
		uint64_t took = us(t);
		line("note", "[D16] asked for the %s, %u MHz: %s %u MHz after %llu us", what, c.askedMHz,
		     c.runningMHz == c.askedMHz ? "running" : "NOT followed, still", c.runningMHz, static_cast<unsigned long long>(took));
	}
	// lowest from the moment a job ends, so that the next one starts from there; or the times of SPEC D16 again
	void restAtOnce(bool on) {
		g9SetClockTimes(h, false, on ? 0 : 5000 * NS_MS, on ? 0 : 30000 * NS_MS);
		g9Pump(h);
		if (on) delay(30000);
	}
	// n jobs of 16 batches, each the flushes the client's first batch page holds; returns their time in us, 0 if one failed
	uint64_t flushJobs(Cl &c, uint32_t n) {
		G9Batch b[G9_JOB_BATCHES];
		for (uint32_t i = 0; i < G9_JOB_BATCHES; i++) b[i] = G9Batch{BATCH_VA, PAGE};
		uint64_t t = now();
		for (uint32_t i = 0; i < n; i++)
			if (!submit(c, b, G9_JOB_BATCHES)) return 0;
		return finished(c, "a job of flushes") ? us(t) + 1 : 0;
	}
	// what a climb costs: how long until the highest clock runs, and what a job of about 5 ms loses by starting from the lowest
	bool climbCost(Cl &c) {
		uint32_t *d = c.batch->cpu(), n = 0;
		while (n + 8 <= PAGE / 4) {
			const uint32_t pc[6] = {PIPE_CONTROL, PC_CS_STALL | PC_DC_FLUSH | PC_RT_FLUSH | PC_DEPTH_FLUSH, 0, 0, 0, 0};
			memcpy(d + n, pc, sizeof(pc));
			n += 6;
		}
		while (n < PAGE / 4) d[n++] = 0;
		d[PAGE / 4 - 2] = MI_BATCH_BUFFER_END;
		flush(d, PAGE);
		restAtOnce(true);
		clockNote("at rest, before a climb");
		follows(G9_CLOCK_HIGH, "highest from rest");
		uint64_t one = flushJobs(c, 1);
		if (!one) return false;
		uint32_t jobs = one >= 5000 ? 1 : uint32_t(5000 / one);
		if (jobs > 60) jobs = 60;				// the queue holds no more
		uint64_t high = flushJobs(c, jobs);
		g9SetClock(h, cfg.clock);				// WORK: asks the lowest now, the highest just before the job
		restAtOnce(true);
		uint64_t climbing = flushJobs(c, jobs);
		restAtOnce(false);
		if (!high || !climbing) return false;
		line("note", "[D16] a job of %u flush jobs: %llu us at the highest clock, %llu us when it starts from the lowest", jobs,
		     static_cast<unsigned long long>(high), static_cast<unsigned long long>(climbing));
		return true;
	}
	bool renderClock() {
		Cl a;
		if (!open(a)) return false;
		G9Clock c = clock();
		line("note", "[D16] limits: lowest %u, efficient %u, highest %u MHz", c.lowMHz, c.efficientMHz, c.highMHz);
		clockNote("after the jobs so far");
		restAtOnce(true);
		clockNote("at rest, its times gone by");
		Cmds &w = fresh();
		w.waitFor(DATA_VA, 1);				// a job that lasts until the CPU lets it go
		w.end();
		if (!submit(a, w)) return false;
		delay(20000);
		g9Pump(h);
		clockNote("20 ms into a job");
		if (cfg.clock != G9_CLOCK_LEAVE) {
			follows(G9_CLOCK_LOW, "lowest");
			follows(G9_CLOCK_HIGH, "highest");
			g9SetClock(h, cfg.clock);
		}
		write(a.data, 0, 1);
		if (!finished(a, "the job that waits for the CPU")) return false;
		if (cfg.clock == G9_CLOCK_WORK && !climbCost(a)) return false;
		restAtOnce(false);
		return close(a);
	}

	// ---- the proofs, in order

	bool start() {
		uint64_t t = now();
		int err = 0;
		h = g9Start(&trace.ops, &cfg, &err);
		if (!h) return fail("g9Start: %d (%s)", err, err == G9_ENOMEM ? "no memory" : err == G9_ELOST ? "the chip did not answer" : "refused");
		line("note", "g9Start took %llu us; force wake answered in %llu us, TLB invalidation in %llu us",
		     static_cast<unsigned long long>(us(t)), static_cast<unsigned long long>(trace.wakeNs / 1000),
		     static_cast<unsigned long long>(trace.tlbNs / 1000));
		line("note", "[DQ 10] device %04x, PCI revision %u", cfg.device, cfg.revision);
		fuses();
		line("note", "[DQ 3] after the start: 2b00=%08x 91b8=%08x 91bc=%08x 91c0=%08x 91c4=%08x", trace.rd(LOOSE_REGS[0]),
		     trace.rd(LOOSE_REGS[1]), trace.rd(LOOSE_REGS[2]), trace.rd(LOOSE_REGS[3]), trace.rd(LOOSE_REGS[4]));
		resetNote("during the start");
		earlyNote("at the start");
		startNotes();
		speedNotes();
		return true;
	}

	bool storeByBatch() {
		Cl a;
		if (!open(a)) return false;
		Cmds &k = fresh();
		k.store(DATA_VA, 0x600D0001);
		k.end();
		uint64_t t = now();
		if (!submit(a, k) || !finished(a, "a store")) return false;
		uint64_t took = us(t);
		if (!expect(a.data, 0, 0x600D0001, "the batch's store") || !idle()) return false;
		line("note", "one job, from submit to finished: %llu us", static_cast<unsigned long long>(took));
		line("note", "[DQ 1, DQ 2] a job ran with the context restore batch (no MI_BATCH_BUFFER_END, bit 27); eir=%08x", trace.rd(EIR));
		imageNotes();
		return close(a);
	}

	bool sixteen() {
		Cl a;
		if (!open(a)) return false;
		G9Batch b[G9_JOB_BATCHES];
		for (uint32_t i = 0; i < G9_JOB_BATCHES; i++) {
			Cmds &k = fresh();
			k.store(DATA_VA + 4 * i, 0x16000000 + i);
			k.end();
			b[i] = batch(a, k);
		}
		if (!submit(a, b, G9_JOB_BATCHES) || !finished(a, "16 batches")) return false;
		for (uint32_t i = 0; i < G9_JOB_BATCHES; i++)
			if (!expect(a.data, i, 0x16000000 + i, "one of 16 batches")) return false;
		return close(a);
	}

	bool twoClients() {
		Cl a, b;
		if (!open(a) || !open(b)) return false;
		Cl *both[2] = {&a, &b};
		for (uint32_t round = 0; round < 2; round++)
			for (uint32_t i = 0; i < 2; i++) {		// b right after a: what a left in a TLB would show
				Cmds &k = fresh();
				if (!round) k.store(DATA_VA, 0xA0000000 + i);
				else k.copy(DATA_VA, DATA_VA + 8);	// reads what it finds at that address
				k.end();
				if (!submit(*both[i], k) || !finished(*both[i], "a job of one of two clients")) return false;
			}
		for (uint32_t i = 0; i < 2; i++)
			if (!expect(both[i]->data, 0, 0xA0000000 + i, i ? "client b's page after its store" : "client a's page after both stored") ||
			    !expect(both[i]->data, 2, 0xA0000000 + i, i ? "what client b read at the shared address" : "what client a read at the shared address"))
				return false;
		return close(a) && close(b);
	}

	bool readOnly() {
		Cl a;
		if (!open(a)) return false;
		Buf *ro = buffer(1);
		if (!ro) return false;
		write(ro, 0, 0x600D600D);
		if (!map(a, DATA_VA + PAGE, ro, G9_MAP_READONLY)) return false;
		Cmds &k = fresh();
		k.copy(DATA_VA + PAGE, DATA_VA);			// the page is there and can be read
		k.end();
		if (!submit(a, k) || !finished(a, "reading a read-only page") || !expect(a.data, 0, 0x600D600D, "what was read there"))
			return false;
		g9SetLimit(h, HANG_MS * NS_MS);
		Cmds &w = fresh();
		w.store(DATA_VA + PAGE, 0xBAD0BAD0);
		w.end();
		uint32_t resets = trace.reset.count;
		if (!submit(a, w)) return false;
		Wait r = wait(a);
		g9SetLimit(h, 2000 * NS_MS);
		if (r == LOST || r == TIMEOUT) return fail("a write to a read-only page: %s", r == LOST ? "the engine was given up" : "no end in 3 s");
		delay(1000);
		if (!expect(ro, 0, 0x600D600D, "the read-only page after a write to it")) return false;
		line("note", "a write to a read-only page: %s", r == DEAD ? "the engine stopped there, the client was ended" : "dropped, the job finished");
		if (trace.reset.count != resets) resetNote("after the refused write");
		else line("note", "[DQ 9] fault register: %08x", trace.rd(FAULT_REG));
		return close(a);
	}

	bool hundredTurns() {
		Cl gate, a, b;
		if (!open(gate) || !open(a) || !open(b)) return false;
		Cmds &w = fresh();
		w.waitFor(DATA_VA, 1);					// holds the engine until both queues are full
		w.end();
		if (!submit(gate, w)) return false;
		Cl *both[2] = {&a, &b};
		G9Stats before = stats();
		for (uint32_t i = 0; i < 100; i++) {
			Cmds &k = fresh();
			k.store(DATA_VA + 4 * (i / 2), 0x100000 * (1 + i % 2) + i / 2);
			k.end();
			if (!submit(*both[i % 2], k)) return false;
		}
		uint64_t t = now();
		write(gate.data, 0, 1);
		if (!finished(gate, "the job that waits for the CPU") || !finished(a, "50 jobs of one client") || !finished(b, "50 jobs of the other"))
			return false;
		line("note", "100 jobs of two clients in turns: %llu us", static_cast<unsigned long long>(us(t)));
		for (uint32_t i = 0; i < 50; i++)
			if (!expect(a.data, i, 0x100000 + i, "a's jobs") || !expect(b.data, i, 0x200000 + i, "b's jobs")) return false;
		uint64_t turns = stats().switches - before.switches;
		if (turns < 100) return fail("only %llu turns for 100 jobs of two waiting clients", static_cast<unsigned long long>(turns));
		return close(gate) && close(a) && close(b);
	}

	bool ringWraps() {
		Cl a;
		if (!open(a)) return false;
		G9Batch b[32];
		for (uint32_t i = 0; i < 32; i++) {
			Cmds &k = fresh();
			k.store(DATA_VA + 4 * i, i + 1);
			k.end();
			b[i] = batch(a, k);
		}
		memset(trace.tailOf, 0, sizeof(trace.tailOf));
		trace.wraps = 0;
		uint64_t t = now();
		for (uint32_t i = 0; i < 600; i++)
			if (!submit(a, &b[i % 32], 1)) return false;
		if (!finished(a, "600 jobs, round the ring")) return false;
		line("note", "600 jobs of one client: %llu us, ring ends passed: %u", static_cast<unsigned long long>(us(t)), trace.wraps);
		for (uint32_t i = 0; i < 32; i++)
			if (!expect(a.data, i, i + 1, "after the ring wrapped")) return false;
		if (trace.wraps < 2) return fail("the ring did not wrap twice");
		return close(a);
	}

	// Other memory at the same address: what is read and written must be the new page's, at once
	bool remapAt(Cl &a, uint64_t va, const char *where) {
		Buf *p = buffer(1), *q = buffer(1);
		if (!p || !q) return false;
		write(p, 0, 0x11110001);
		write(q, 0, 0x22220002);
		for (uint32_t round = 0; round < 3; round++) {
			Buf *m = round & 1 ? q : p;
			uint32_t mark = round & 1 ? 0x22220002 : 0x11110001;
			if (!map(a, va, m)) return false;
			Cmds &k = fresh();
			k.copy(va, DATA_VA + 4 * round);
			k.store(va + 4 + 4 * round, mark + 0x100 * round);
			k.end();
			if (!submit(a, k) || !finished(a, where)) return false;
			if (!expect(a.data, round, mark, where) || !expect(m, 1 + round, mark + 0x100 * round, where)) return false;
			if (!unmap(a, va, 1)) return false;
		}
		// the pages taken away were not written afterwards
		return expect(p, 2, 0, "a page no longer mapped") && expect(q, 1, 0, "a page not yet mapped") &&
		       expect(q, 3, 0, "a page no longer mapped");
	}
	bool remap() {
		Cl a;
		if (!open(a)) return false;
		if (!remapAt(a, DATA_VA + 8 * PAGE, "a page mapped anew, same page table") ||
		    !remapAt(a, FAR_VA, "a page mapped anew, new page tables"))
			return false;
		line("note", "[DQ 8] new memory at an old address was seen at once, with the tables kept and with them rebuilt");
		return close(a);
	}

	bool endless() {
		Cl a, b;
		uint32_t before[SEEN], after[SEEN];
		if (!open(a) || !open(b) || !registers(b, before)) return false;
		for (uint32_t i = 0; i < SEEN; i++) line("note", "[DQ 12, DQ 14] a client reads %04x = %08x", CTX_SEEN[i], before[i]);
		G9Stats s0 = stats();
		uint32_t resets = trace.reset.count;
		g9SetLimit(h, HANG_MS * NS_MS);
		uint32_t at = a.at;
		Cmds &loop = fresh();
		loop.jump(BATCH_VA + at);				// to itself, for ever
		loop.dw(0);
		uint64_t t = now();
		if (!submit(a, loop)) return false;
		for (uint32_t i = 0; i < 20; i++) {
			g9Pump(h);
			delay(20);
		}
		Cmds &k = fresh();
		k.store(DATA_VA, 0x1AB0C3A7);
		k.end();
		if (!submit(b, k)) return false;
		Wait r = wait(a);
		if (r != DEAD) {
			write(a.batch, at / 4, MI_BATCH_BUFFER_END);	// let the loop out, so that the engine is not left spinning
			return fail("an endless batch: %s", r == LOST ? "the engine did not come out of its reset" :
			            r == DONE ? "it counts as finished" : "not ended in 3 s");
		}
		uint64_t ended = us(t);
		if (!finished(b, "the innocent client's job behind the endless one") || !expect(b.data, 0, 0x1AB0C3A7, "the innocent client's store"))
			return false;
		g9SetLimit(h, 2000 * NS_MS);
		if (g9Dead(b.c)) return fail("the innocent client was ended too");
		if (stats().hangs != s0.hangs + 1) return fail("the core counts %llu hangs", static_cast<unsigned long long>(stats().hangs - s0.hangs));
		line("note", "an endless batch with a limit of %u ms was ended after %llu us", HANG_MS, static_cast<unsigned long long>(ended));
		printDump("the engine as the endless batch had it, before the reset", trace.beforeReset);
		if (trace.reset.count != resets) resetNote("of the hung engine");
		if (!registers(b, after)) return false;
		uint32_t differ = 0;
		for (uint32_t i = 0; i < SEEN; i++)
			if (before[i] != after[i]) {
				differ++;
				line("note", "[DQ 12] register %04x of the innocent client: %08x before the reset, %08x after", CTX_SEEN[i], before[i], after[i]);
			}
		if (!differ) line("note", "[DQ 12] the innocent client reads the same %u registers after the reset", SEEN);
		return close(a) && close(b);
	}

	bool stop() {
		uint64_t t = now();
		int r = g9Stop(h);
		h = nullptr;
		gone = r == G9_ELOST;
		if (r != G9_OK) return fail("g9Stop: %d", r);
		line("note", "g9Stop took %llu us", static_cast<unsigned long long>(us(t)));
		return true;
	}

	bool startAgain() {
		int err = 0;
		h = g9Start(&trace.ops, &cfg, &err);
		if (!h) return fail("g9Start after g9Stop: %d", err);
		Cl a;
		if (!open(a)) return false;
		Cmds &k = fresh();
		k.store(DATA_VA, 0x2000D);
		k.end();
		if (!submit(a, k) || !finished(a, "a store after the second start") || !expect(a.data, 0, 0x2000D, "a store after the second start"))
			return false;
		return close(a) && stop();
	}

	bool all() {
		struct P { const char *name; bool (Proofs::*fn)(); };
		static const P list[] = {
			{"start", &Proofs::start}, {"a store by a batch", &Proofs::storeByBatch}, {"16 batches in one job", &Proofs::sixteen},
			{"two clients, neither sees the other's memory", &Proofs::twoClients}, {"a read-only page stays unchanged", &Proofs::readOnly},
			{"100 turns", &Proofs::hundredTurns}, {"the ring wraps", &Proofs::ringWraps},
			{"other memory at the same address", &Proofs::remap}, {"an endless batch is ended, the other client goes on", &Proofs::endless},
			{"a client's own registers", &Proofs::ownRegisters}, {"sleep and wake", &Proofs::sleepWake},
			{"the cache tables", &Proofs::cacheTables},
			{"the render clock", &Proofs::renderClock},
			{"stop", &Proofs::stop}, {"start again", &Proofs::startAgain},
		};
		bool good = true;
		for (const P &p : list) {
			line("note", "running: %s", p.name);		// if the PC freezes, the last of these says where
			why[0] = 0;
			good = (this->*p.fn)() && canaries();
			if (!good) {
				line("FAILED", "%s: %s", p.name, why);
				why[0] = 0;
				if (!canaries()) line("FAILED", "also: %s", why);
				printDump("the engine before the last reset that followed a submission", trace.beforeReset);
				if (h) {
					Dump d{};
					trace.dump(d);
					printDump("the engine now", d);
					fuses();
				} else
					printDump("the engine when the core let go of it", trace.atRelease);
				line("note", "device %04x revision %u, global table %u entries, ours from %u", cfg.device, cfg.revision, cfg.entries, cfg.border);
				break;
			}
			line("ok", "%s", p.name);
		}
		if (h && g9Stop(h) != G9_OK) gone = true;
		h = nullptr;
		if (!gone)		// memory a lost engine may still reach is not given back
			while (nbufs) trace.in.free(trace.in.ctx, &bufs[--nbufs].m);
		return good;
	}
};

}

// Runs all proofs. true: every one passed. ops and cfg as for g9Start
inline bool run(const G9Ops &ops, const G9Config &cfg, const Out &out) {
	auto *p = static_cast<detail::Proofs *>(ops.heap(ops.ctx, sizeof(detail::Proofs)));
	if (!p) {
		out.line(out.ctx, "FAILED  no memory for the proofs");
		return false;
	}
	p->trace.init(ops);
	p->trace.entries = cfg.entries;
	p->cfg = cfg;
	p->out = out;
	bool good = p->all();
	ops.unheap(ops.ctx, p, sizeof(detail::Proofs));
	return good;
}

}
