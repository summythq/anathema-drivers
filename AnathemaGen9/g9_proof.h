// What g9 has to show on a chip, with nothing but its operations and its registers: the same code runs on the simulated chip (g9_test.cpp,
// "proofs") and on a real one, from Linux (tests/g9_vfio.cpp) or in the kext's self test (AnathemaGen9.cpp). It stops at the first thing that fails and writes down what the chip says then, so
// that one run by somebody far away is worth something.
// SPDX-License-Identifier: MIT
#pragma once
#include "g9.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#include <string.h>
#else
#include <stdio.h>
#include <string.h>
#endif

namespace g9proof {
enum : uint32_t { SDI = 0x20u << 23 | 2, BBE = 0x0au << 23, LRI1 = 0x22u << 23 | 1, SRM = 0x24u << 23 | 2, SEMA = 0x1cu << 23 | 2 | 1 << 15 | 4 << 12, GGTT = 1 << 22, GPR0 = 0x2600, IMR = 0x20a8 };

struct Proof {
	G9Ops o; G9Config cfg; uint64_t hangNs;         // how long a job may take in the test with one that never ends
	void (*line)(void *, const char *) = nullptr;   // where a line goes, without its end
	void *lineCtx = nullptr;
	G9 g;                                           // large: a Proof belongs on the heap
	int failed = 0, passed = 0;

	template <class... A> void say(const char *f, A... a) { char b[200]; snprintf(b, sizeof b, f, a...); line(lineCtx, b); }
	bool ok(bool c, const char *what) { if (c) passed++; else { failed++; say("    FAILED: %s", what); } return c; }
	G9Mem pages(uint32_t n) { G9Mem m = {}; if (!o.alloc(o.ctx, n, &m)) memset(&m, 0, sizeof m); return m; }
	void drop(G9Mem &m) { if (m.cpu) o.free(o.ctx, &m); m.cpu = nullptr; }
	static uint32_t *dw(const G9Mem &m, uint32_t page = 0) { return (uint32_t *)m.cpu + page * 1024; }
	static uint32_t *store(uint32_t *p, uint64_t va, uint32_t v) { *p++ = SDI; *p++ = (uint32_t)va; *p++ = (uint32_t)(va >> 32); *p++ = v; return p; }
	static uint32_t *end(uint32_t *p) { *p++ = BBE; *p++ = 0; return p; }
	bool until(bool (*done)(const G9 *, const G9Space *), const G9Space *s, uint64_t ns)
	{
		for (const uint64_t t = o.now(o.ctx); !done(&g, s); o.delay(o.ctx, 20)) { g9Pump(&g); if (o.now(o.ctx) - t > ns) return false; }
		return true;
	}
	bool idle(uint64_t ns = 8000000000ull) { return until([](const G9 *h, const G9Space *) { return g9Idle(h); }, nullptr, ns); }
	bool over(const G9Space *s) { return until([](const G9 *, const G9Space *x) { return x->completed == x->submitted; }, s, 8000000000ull); }
	bool job(G9Space *s, uint64_t va, uint32_t bytes)
	{
		G9Batch b = {va, bytes}; uint64_t q = 0;
		return ok(g9Submit(&g, s, &b, 1, &q) == G9_OK, "a job is taken") && ok(over(s), "it ends") && ok(s->good == q && !s->dead, "it ends well");
	}
	struct Client { G9Space *s; G9Mem m; };         // code in page 0, what it writes in page 1, at the same addresses in each
	enum : uint64_t { VA = 0x400000 };
	bool open(Client &c, uint32_t n = 2)
	{
		int e = 0; c.m = pages(n); c.s = g9Open(&g, &e);
		return ok(c.m.cpu && c.s, "a client") && ok(g9Map(&g, c.s, VA, c.m.bus, n, 0) == G9_OK, "its memory");
	}
	// its pages go back only if the chip is sure to have let go of them
	void close(Client &c) { if (c.s) g9Close(&g, c.s); if (!g.stuck) drop(c.m); c.s = nullptr; }

	bool simple()                                   // one word, at low, high and highest addresses
	{
		Client c = {}; bool r = open(c);
		static const uint64_t at[] = {0x100000, 0x7fffffffc000, 0xffffeffe00000000};
		for (uint64_t va : at) {
			if (!r) break;
			end(store(dw(c.m), va + 4096, 0xc0de0000 + (uint32_t)(va >> 40)));
			r = ok(g9Map(&g, c.s, va, c.m.bus, 2, 0) == G9_OK, "a mapping") && job(c.s, va, 24) && ok(dw(c.m, 1)[0] == 0xc0de0000 + (uint32_t)(va >> 40), "the word arrived");
		}
		close(c); return r;
	}
	bool apart()                                    // two clients, one address, and neither finds the other's register
	{
		Client c[2] = {}; bool r = open(c[0]) && open(c[1]); uint32_t last[2] = {};
		for (uint32_t i = 0; r && i < 100; i++) {
			const uint32_t k = i * 5 / 3 & 1, v = (k + 1) << 16 | i; uint32_t *p = dw(c[k].m);
			*p++ = SRM; *p++ = GPR0; *p++ = (uint32_t)VA + 4104; *p++ = 0; *p++ = LRI1; *p++ = GPR0; *p++ = v;
			end(store(p, VA + 4096, v));
			const uint32_t other = dw(c[!k].m, 1)[0];
			r = job(c[k].s, VA, 64) && ok(dw(c[k].m, 1)[0] == v, "its own memory") && ok(dw(c[!k].m, 1)[0] == other, "not the other's") && ok(dw(c[k].m, 1)[2] == last[k], "its own register");
			last[k] = v;
		}
		close(c[0]); close(c[1]); return r;
	}
	bool forbidden()                                // the global table, a register, a page that is only to be read
	{
		Client c = {}; G9Mem ro = pages(1); bool r = open(c) && ok(ro.cpu, "a page") && ok(g9Map(&g, c.s, VA + 0x10000, ro.bus, 1, G9_MAP_READONLY) == G9_OK, "a page to read");
		if (r) {
			volatile uint32_t *status = (uint32_t *)g.fixed.cpu + 0x3c0;    // a word of the driver's status page that nobody uses
			const uint32_t was = *status, mask = o.rd(o.ctx, IMR); uint32_t *p = dw(c.m);
			*p++ = SDI | GGTT; *p++ = (g.base << 12) + 0xf00; *p++ = 0; *p++ = 0xbad;
			*p++ = LRI1; *p++ = IMR; *p++ = ~mask;  // which interrupts are masked: harmless if it did get through, as nobody waits for one
			p = store(p, VA + 0x10000, 0xbad); end(store(p, VA + 4096, 7));
			r = job(c.s, VA, 128) && ok(dw(c.m, 1)[0] == 7, "the allowed one arrived") && ok(*status == was, "the driver's page is untouched") &&
			    ok(o.rd(o.ctx, IMR) == mask, "the register is untouched") && ok(dw(ro)[0] == 0, "the page to read is untouched");
		}
		close(c); if (!g.stuck) drop(ro); return r;
	}
	bool takenAway()                                // another page at the same address each time: the chip must not remember the last
	{
		Client c = {}; bool r = open(c); G9Mem old = {};
		for (uint32_t i = 0; r && i < 200; i++) {
			G9Mem m = pages(1);
			r = ok(m.cpu && g9Map(&g, c.s, 0x800000, m.bus, 1, 0) == G9_OK, "a page");
			end(store(dw(c.m), 0x800000, 1000 + i));
			r = r && job(c.s, VA, 24) && ok(dw(m)[0] == 1000 + i, "the new page got the word") && ok(!old.cpu || dw(old)[0] == 999 + i, "the old one didn't") &&
			    ok(g9Unmap(&g, c.s, 0x800000, 1) == G9_OK, "taken away") && ok(g9Quiesce(&g, c.s), "forgotten");
			if (!r) break;                  // m stays: who knows who still has it
			drop(old); old = m;
		}
		if (r) drop(old);
		close(c); return r;
	}
	bool many()                                     // five clients, 600 jobs each
	{
		enum { N = 5 }; Client c[N] = {}; bool r = true; uint32_t left[N];
		for (int i = 0; i < N; i++) { r = r && open(c[i]); left[i] = 600; }
		for (int i = 0; r && i < N; i++) for (uint32_t k = 0; k < 16; k++) end(store(dw(c[i].m) + k * 16, VA + 4096 + 4 * k, 0x77 + k));
		const uint64_t t = o.now(o.ctx);
		for (bool more = r; more && r;) {
			more = false;
			for (int i = 0; r && i < N; i++) if (left[i]) {
				more = true;
				G9Batch b[16]; const uint32_t n = 1 + (left[i] * 5 + (uint32_t)i) % 16;
				for (uint32_t k = 0; k < n; k++) b[k] = {VA + (uint64_t)k * 64, 64};
				const int x = g9Submit(&g, c[i].s, b, n, nullptr);
				if (x == G9_OK) left[i]--; else { r = ok(x == G9_EFULL, "taken, or no room yet"); g9Pump(&g); o.delay(o.ctx, 10); }
				r = r && ok(o.now(o.ctx) - t < 60000000000ull, "within a minute");
			}
		}
		r = r && ok(idle(), "all end");
		for (int i = 0; r && i < N; i++) r = ok(c[i].s->good == 600, "all 600") && ok(dw(c[i].m, 1)[15] == 0x77 + 15, "the last word");
		if (r) say("    3000 jobs in %llu ms", (unsigned long long)(o.now(o.ctx) - t) / 1000000);
		for (Client &x : c) close(x);
		return r;
	}
	bool endless()                                  // a job that never ends: its client is out, the other goes on
	{
		Client bad = {}, good = {}; bool r = open(bad) && open(good); const uint64_t limit = g.limitNs, hangs = g.st.hangs;
		if (r) {
			uint32_t *p = dw(bad.m); *p++ = SEMA; *p++ = 1; *p++ = (uint32_t)VA + 4096; *p++ = 0; end(p);
			end(store(dw(good.m), VA + 4096, 42));
			g.limitNs = hangNs; G9Batch b = {VA, 32}; uint64_t q = 0;
			r = ok(g9Submit(&g, bad.s, &b, 1, nullptr) == G9_OK && g9Submit(&g, good.s, &b, 1, &q) == G9_OK, "both are taken") && ok(idle(), "it is stopped");
			r = r && ok(!g.lost, "the chip answered the reset") && ok(bad.s->dead && g.st.hangs == hangs + 1, "its client is out") && ok(good.s->good == q && dw(good.m, 1)[0] == 42, "the other's job is done");
			for (int i = 0; r && i < 20; i++) { dw(good.m, 1)[0] = 0; r = job(good.s, VA, 32) && ok(dw(good.m, 1)[0] == 42, "and the next ones"); }
			g.limitNs = limit;
		}
		close(bad); close(good); return r;
	}

	void state()                                    // what the chip says when something went wrong
	{
		static const struct { const char *n; uint32_t r; } regs[] = {{"tail", 0x2030}, {"head", 0x2034}, {"start", 0x2038}, {"ctl", 0x203c}, {"acthd", 0x2074}, {"acthd hi", 0x205c}, {"ipeir", 0x2064},
			{"ipehr", 0x2068}, {"instdone", 0x206c}, {"instps", 0x2070}, {"hws", 0x2080}, {"mi_mode", 0x209c}, {"imr", 0x20a8}, {"eir", 0x20b0}, {"esr", 0x20b8}, {"execlist", 0x2234}, {"execlist hi", 0x2238},
			{"gfx_mode", 0x229c}, {"csb ptr", 0x23a0}, {"fault", 0x4094}, {"fault va", 0x4b10}, {"fault va hi", 0x4b14}, {"fuse2", 0x9120}, {"reset", 0x941c}, {"clock", 0xa01c}, {"forcewake", 0xa278}, {"fw ack", 0xd84}};
		for (auto &x : regs) say("  chip: %s %08x", x.n, o.rd(o.ctx, x.r));
		for (uint32_t i = 0; i < 6; i++) say("  chip: status entry %u %08x %08x", i, o.rd(o.ctx, 0x2370 + 8 * i), o.rd(o.ctx, 0x2374 + 8 * i));
		say("  driver: up %d lost %d stuck %d awake %d, csb %u, jobs %llu runs %llu hangs %llu resets %llu", g.up, g.lost, g.stuck, g.awake, g.csb, (unsigned long long)g.st.jobs,
			(unsigned long long)g.st.runs, (unsigned long long)g.st.hangs, (unsigned long long)g.st.resets);
	}
	int run(int rounds)                             // 0: all of it holds
	{
		static const struct { const char *n; bool (Proof::*f)(); } all[] = {{"a word at three addresses", &Proof::simple}, {"two clients at one address", &Proof::apart}, {"what a client mustn't do", &Proof::forbidden},
			{"pages taken away", &Proof::takenAway}, {"3000 jobs of five clients", &Proof::many}, {"a job that never ends", &Proof::endless}};
		int e = 0;
		for (int i = 0; i < rounds && !failed; i++) {
			memset((void *)&g, 0, sizeof g);
			if (rounds > 1) say("round %d of %d", i + 1, rounds);
			if (!ok((e = g9Start(&g, &o, &cfg)) == G9_OK, "the engine starts")) { say("  g9Start: %d", e); state(); break; }
			if (!i) say("%s GT%d, revision %d: %u execution units, slices %x, subslices %x", g.chip->name, g.chip->gt, cfg.revision, g.eus, g.slices, g.subslices);
			for (auto &x : all) {
				const int was = failed; const bool r = (this->*x.f)() && failed == was;
				say("  %s %s", r ? "ok    " : "FAILED", x.n);
				if (!r) { failed += failed == was; state(); break; }
			}
			if (!failed) ok(g9Leftovers(&g) == 0, "nothing left in the global table");
			g9Stop(&g);
		}
		say("%s: %d checks, %d failed", failed ? "FAILED" : "ALL OF IT HOLDS", passed + failed, failed);
		return failed != 0;
	}
};
}
