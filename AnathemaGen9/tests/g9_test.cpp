// Host tests of g9 on the simulated chip (g9_sim.h, written from i915 and Intel's manuals by somebody who didn't see g9.cpp).
// SPDX-License-Identifier: MIT
#include "../g9.h"
#include "g9_sim.h"
#include "../g9_proof.h"
#include <memory>

static int failed, passed;
#define CHECK(x) do { if (x) passed++; else { failed++; printf("  FAILED %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)

enum : uint32_t { SDI = 0x20u << 23 | 2, BBE = 0x0au << 23, LRI1 = 0x22u << 23 | 1, SRM = 0x24u << 23 | 2, SEMA = 0x1cu << 23 | 2 | 1 << 15 | 4 << 12, GGTT = 1 << 22 };
enum { BORDER_ENTRIES = 65536, GGTT_ENTRIES = 524288 };

struct Rig {                                    // a chip, the driver on it, and pages for its clients
	std::unique_ptr<G9Sim> sim{new G9Sim};
	std::unique_ptr<G9> g{new G9()};
	G9Ops ops = sim->ops();
	int started;
	explicit Rig(uint16_t dev = 0x3e92, uint8_t rev = 0) { started = start(dev, rev); }
	int start(uint16_t dev, uint8_t rev) { *g = G9(); G9Config c = {dev, rev, GGTT_ENTRIES, BORDER_ENTRIES}; return g9Start(g.get(), &ops, &c); }
	G9Mem pages(uint32_t n) { G9Mem m = {}; ops.alloc(ops.ctx, n, &m); return m; }
	void drop(G9Mem &m) { ops.free(ops.ctx, &m); }
	void impatient() { CHECK(g->limitNs == 3000000000ull); g->limitNs = 30000000; }      // 3 s of the chip's time take the simulation half a minute
	bool run(int ms = 10000) { for (int i = 0; i < ms * 20 && !g9Idle(g.get()); i++) { g9Pump(g.get()); ops.delay(ops.ctx, 50); } return g9Idle(g.get()); }
	void end(int extra = 0)                     // everything given back, no rule of the chip broken
	{
		g9Stop(g.get());
		CHECK(sim->violations == 0);
		CHECK(sim->allocs == extra);
		CHECK(sim->heaps == 0);
	}
};
static uint32_t *dw(G9Mem &m, uint32_t page = 0) { return (uint32_t *)m.cpu + page * 1024; }
static void store(uint32_t *&p, uint64_t va, uint32_t v) { *p++ = SDI; *p++ = (uint32_t)va; *p++ = (uint32_t)(va >> 32); *p++ = v; }

static void startStop()
{
	for (uint16_t dev : {0x1912, 0x1916, 0x5912, 0x5917, 0x3e92, 0x3ea0, 0x9bc5, 0x9b41})
		for (uint8_t rev : {0, 2, 7}) {
			Rig r(dev, rev);
			CHECK(r.started == G9_OK);
			CHECK(r.g->eus == 24);
			CHECK(r.g->st.hangs == 0);
			r.end();
		}
	CHECK(!g9Probe(0x0412)); CHECK(!g9Probe(0x5a84)); CHECK(!g9Probe(0x3184)); CHECK(!g9Probe(0x8a52)); CHECK(!g9Probe(0x9a49)); CHECK(!g9Probe(0xffff));
	CHECK(g9GgttEntries(0) == 0 && g9GgttEntries(3 << 6) == 1048576);
}
static void handsOff()
{
	{ Rig r(0x0412); CHECK(r.started == G9_EINVAL); CHECK(r.sim->allocs == 0); CHECK(r.sim->violations == 0); }
	{ Rig r; r.end(); r.sim->wakes = false; CHECK(r.start(0x3e92, 0) == G9_ELOST); CHECK(r.sim->allocs == 0); CHECK(r.sim->violations == 0); }
	{ Rig r; r.end(); r.sim->reg[0x9120] = ~0u; CHECK(r.start(0x3e92, 0) == G9_EINVAL); CHECK(r.sim->allocs == 0); }
	{ Rig r; r.end(); r.sim->resetWorks = false; CHECK(r.start(0x3e92, 0) == G9_ELOST); CHECK(r.g->stuck); }   // keeps its memory: the chip may still use it
	{ Rig r; r.end(); CHECK(r.start(0x3e92, 0) == G9_OK); r.end(); }          // and it starts a second time
}
static void oneStore()
{
	Rig r; int e; uint64_t seq = 0;
	G9Space *s = g9Open(r.g.get(), &e); CHECK(s);
	G9Mem m = r.pages(2);
	const uint64_t at[] = {0x100000, 0x7ffffffff000 - 0x3000, 0xffffeffe00000000};      // low, high, and as Mesa names the upper half
	for (uint64_t va : at) {
		uint32_t *p = dw(m);
		CHECK(g9Map(r.g.get(), s, va, m.bus, 2, 0) == G9_OK);
		store(p, va + 4096, 0xc0de0000 + (uint32_t)(va >> 40)); *p++ = BBE; *p++ = 0;
		G9Batch b = {va, 24};
		CHECK(g9Submit(r.g.get(), s, &b, 1, &seq) == G9_OK);
		CHECK(r.run());
		CHECK(s->good == seq);
		CHECK(dw(m, 1)[0] == 0xc0de0000 + (uint32_t)(va >> 40));
		CHECK(g9Unmap(r.g.get(), s, va, 2) == G9_OK);
		CHECK(g9Quiesce(r.g.get(), s));
		CHECK(s->top && !s->prune);
	}
	const int before = r.sim->allocs;
	for (uint32_t i = 0; i < 40; i++) {                 // empty page tables go back: else a client could fill the memory with them
		const uint64_t va = (uint64_t)i << 39;
		CHECK(g9Map(r.g.get(), s, va, m.bus, 1, 0) == G9_OK); g9Unmap(r.g.get(), s, va, 1); g9Quiesce(r.g.get(), s);
	}
	CHECK(r.sim->allocs == before);
	r.drop(m); g9Close(r.g.get(), s);
	CHECK(g9Leftovers(r.g.get()) == 0);
	r.end();
}
static void apart()                             // the same address in every client is different memory, and none finds another's registers
{
	Rig r(0x5917); int e;
	enum { N = 12 };
	G9Space *s[N]; G9Mem m[N];
	const uint64_t va = 0x400000;
	for (int i = 0; i < N; i++) {
		s[i] = g9Open(r.g.get(), &e); CHECK(s[i]); m[i] = r.pages(2);
		CHECK(g9Map(r.g.get(), s[i], va, m[i].bus, 2, 0) == G9_OK);
	}
	uint64_t seq[N] = {};
	for (int round = 0; round < 200; round++) {
		const int i = (round * 7) % N;
		while (s[i]->submitted != s[i]->completed) { g9Pump(r.g.get()); r.ops.delay(r.ops.ctx, 5); }
		uint32_t *p = dw(m[i]);
		*p++ = SRM; *p++ = 0x2600; *p++ = (uint32_t)va + 4096 + 8; *p++ = 0;          // what the register held: its own last value
		*p++ = LRI1; *p++ = 0x2600; *p++ = 0x1000u * i + round;
		store(p, va + 4096, 0x1000u * i + round); *p++ = BBE; *p++ = 0;
		const uint32_t before = dw(m[i], 1)[0];
		G9Batch b = {va, 64};
		CHECK(g9Submit(r.g.get(), s[i], &b, 1, &seq[i]) == G9_OK);
		while (s[i]->submitted != s[i]->completed) { g9Pump(r.g.get()); r.ops.delay(r.ops.ctx, 5); }
		CHECK(dw(m[i], 1)[0] == 0x1000u * i + round);
		CHECK(dw(m[i], 1)[2] == before);
	}
	CHECK(r.run());
	for (int i = 0; i < N; i++) { CHECK(s[i]->good == seq[i]); g9Close(r.g.get(), s[i]); r.drop(m[i]); }
	r.end();
}
static void manyJobs()                          // rings wrap, queues fill, nobody is forgotten
{
	Rig r; int e;
	enum { N = 5 };
	G9Space *s[N]; G9Mem m[N]; uint32_t left[N], put[N] = {};
	for (int i = 0; i < N; i++) {
		s[i] = g9Open(r.g.get(), &e); m[i] = r.pages(2); left[i] = 600; g9Map(r.g.get(), s[i], 0x10000, m[i].bus, 2, 0);
		uint32_t *p = dw(m[i]);
		for (int k = 0; k < 16; k++) { p = dw(m[i]) + k * 16; store(p, 0x11000 + 4 * k, 0x77 + k); *p++ = BBE; }
	}
	int full = 0;
	for (bool more = true; more;) {
		more = false;
		for (int i = 0; i < N; i++) if (left[i]) {
			more = true;
			G9Batch b[16]; const uint32_t n = 1 + (left[i] * 5 + i) % 16;
			for (uint32_t k = 0; k < n; k++) b[k] = {0x10000 + (uint64_t)k * 64, 64};
			const int x = g9Submit(r.g.get(), s[i], b, n, nullptr);
			if (x == G9_EFULL) { full++; r.ops.delay(r.ops.ctx, 100); g9Pump(r.g.get()); }
			else { CHECK(x == G9_OK); left[i]--; put[i]++; }
		}
	}
	CHECK(r.run()); CHECK(full > 0);
	for (int i = 0; i < N; i++) { CHECK(s[i]->good == 600); CHECK(dw(m[i], 1)[0] == 0x77); g9Close(r.g.get(), s[i]); r.drop(m[i]); }
	r.end();
}
static void fullRing()                          // the longest jobs (early Kaby Lake needs more commands): the ring is full before the list of jobs is
{
	Rig r(0x5912, 0); int e, full = 0; uint32_t most = 0;
	G9Space *s = g9Open(r.g.get(), &e); G9Mem m = r.pages(2);
	g9Map(r.g.get(), s, 0x10000, m.bus, 2, 0);
	uint32_t *p = dw(m); store(p, 0x11000, 9); *p++ = BBE; *p++ = 0;
	G9Batch b[16]; for (G9Batch &x : b) x = {0x10000, 24};
	for (int i = 0; i < 400;) {
		const int x = g9Submit(r.g.get(), s, b, 16, nullptr);
		if (x == G9_OK) { i++; if (s->submitted - s->completed > most) most = (uint32_t)(s->submitted - s->completed); }
		else { CHECK(x == G9_EFULL); full++; r.ops.delay(r.ops.ctx, 20); g9Pump(r.g.get()); }
	}
	CHECK(r.run()); CHECK(s->good == 400 && !s->dead); CHECK(full > 0); CHECK(most < G9_JOBS - 1);
	g9Close(r.g.get(), s); r.drop(m); r.end();
}
static void hang()                              // a job that never ends: its client is out, the others notice nothing
{
	Rig r(0x5912, 4); int e;
	r.impatient();
	G9Space *bad = g9Open(r.g.get(), &e), *good = g9Open(r.g.get(), &e);
	G9Mem m = r.pages(2), n = r.pages(2);
	g9Map(r.g.get(), bad, 0x10000, m.bus, 2, 0); g9Map(r.g.get(), good, 0x10000, n.bus, 2, 0);
	uint32_t *p = dw(m);
	*p++ = SEMA; *p++ = 1; *p++ = 0x11000; *p++ = 0; *p++ = BBE; *p++ = 0;          // waits for a word that nobody writes
	p = dw(n); store(p, 0x11000, 42); *p++ = BBE; *p++ = 0;
	G9Batch b = {0x10000, 32}; uint64_t s1, s2;
	CHECK(g9Submit(r.g.get(), bad, &b, 1, &s1) == G9_OK); CHECK(g9Submit(r.g.get(), good, &b, 1, &s2) == G9_OK);
	CHECK(r.run());
	CHECK(bad->dead && !bad->good); CHECK(bad->completed == s1); CHECK(good->good == s2 && !good->dead); CHECK(dw(n, 1)[0] == 42);
	CHECK(r.g->st.hangs == 1);
	CHECK(g9Submit(r.g.get(), bad, &b, 1, nullptr) == G9_EDEAD);
	for (int i = 0; i < 5; i++) { dw(n, 1)[0] = 0; CHECK(g9Submit(r.g.get(), good, &b, 1, &s2) == G9_OK); CHECK(r.run()); CHECK(dw(n, 1)[0] == 42); }
	g9Close(r.g.get(), bad);
	// closed in the middle of such a job
	bad = g9Open(r.g.get(), &e); CHECK(bad); g9Map(r.g.get(), bad, 0x10000, m.bus, 2, 0);
	g9Submit(r.g.get(), bad, &b, 1, nullptr); CHECK(r.g->run == bad); g9Close(r.g.get(), bad); CHECK(!r.g->run && r.g->st.resets == 3);     // the start's, the first hang's, this one's
	CHECK(g9Submit(r.g.get(), good, &b, 1, &s2) == G9_OK); CHECK(r.run()); CHECK(good->good == s2);
	g9Close(r.g.get(), good); r.drop(m); r.drop(n);
	r.end();
}
static void deadChip()                          // it hangs and doesn't answer the reset: nothing is given back, nothing touches it again
{
	Rig r; int e;
	r.impatient();
	G9Space *s = g9Open(r.g.get(), &e); G9Mem m = r.pages(2);
	g9Map(r.g.get(), s, 0x10000, m.bus, 2, 0);
	uint32_t *p = dw(m); *p++ = SEMA; *p++ = 1; *p++ = 0x11000; *p++ = 0; *p++ = BBE;
	G9Batch b = {0x10000, 32};
	g9Submit(r.g.get(), s, &b, 1, nullptr);
	r.sim->resetWorks = false;
	CHECK(r.run()); CHECK(r.g->lost && r.g->stuck); CHECK(!g9Quiesce(r.g.get(), s) );
	CHECK(g9Submit(r.g.get(), s, &b, 1, nullptr) == G9_ELOST); CHECK(!g9Open(r.g.get(), &e) && e == G9_ELOST);
	const int kept = r.sim->allocs;
	g9Close(r.g.get(), s); g9Stop(r.g.get());
	CHECK(r.sim->allocs == kept); CHECK(r.sim->violations == 0);
}
static void rude()                              // what a client mustn't do does nothing
{
	Rig r; int e;
	G9Space *s = g9Open(r.g.get(), &e); G9Mem m = r.pages(3);
	CHECK(g9Map(r.g.get(), s, 0x10000, m.bus, 2, 0) == G9_OK);
	CHECK(g9Map(r.g.get(), s, 0x12000, m.bus + 2, 1, G9_MAP_READONLY) == G9_OK);
	uint32_t *p = dw(m);
	const uint32_t mode = r.sim->reg[0x229c];
	*p++ = SDI | GGTT; *p++ = r.g->base << 12; *p++ = 0; *p++ = 0xbad;       // the driver's status page
	*p++ = LRI1; *p++ = 0x229c; *p++ = 0x80000000;                          // execlists off
	*p++ = LRI1; *p++ = 0x24d0; *p++ = 0x2080;                              // its own list of allowed registers
	store(p, 0x12000, 0xbad);                                               // read only
	store(p, 0x11000, 7); *p++ = BBE; *p++ = 0;
	G9Batch b = {0x10000, 256}; uint64_t q;
	CHECK(g9Submit(r.g.get(), s, &b, 1, &q) == G9_OK); CHECK(r.run()); CHECK(s->good == q);
	CHECK(r.sim->privileged >= 3); CHECK(r.sim->roWrites == 1); CHECK(dw(m, 2)[0] == 0); CHECK(dw(m, 1)[0] == 7); CHECK(r.sim->reg[0x229c] == mode);
	CHECK(g9Map(r.g.get(), s, 0x11000, m.bus, 1, 0) == G9_EINVAL);           // mapped already
	CHECK(g9Map(r.g.get(), s, 0x800000000000 - 4096, m.bus, 1, 0) == G9_OK);
	CHECK(g9Map(r.g.get(), s, 0x1000000000000, m.bus, 1, 0) == G9_EINVAL);
	CHECK(g9Map(r.g.get(), s, 0xfffffffffffff000, m.bus, 2, 0) == G9_EINVAL);
	CHECK(g9Map(r.g.get(), s, 0x20001, m.bus, 1, 0) == G9_EINVAL);
	const uint64_t far = 1ull << 39;
	CHECK(g9Map(r.g.get(), s, 0x20000, &far, 1, 0) == G9_EINVAL);
	b.va = 0x10004; CHECK(g9Submit(r.g.get(), s, &b, 1, &q) == G9_EINVAL);
	CHECK(g9Submit(r.g.get(), s, &b, 0, &q) == G9_EINVAL); CHECK(g9Submit(r.g.get(), s, &b, 17, &q) == G9_EINVAL);
	// all places taken
	int n = 0; while (g9Open(r.g.get(), &e)) n++;
	CHECK(n == G9_SPACES - 2 && e == G9_EFULL);
	r.drop(m); r.end();
}
static void unmapped()                          // pages go back only when the chip no longer reaches them
{
	Rig r; int e;
	G9Space *s = g9Open(r.g.get(), &e); G9Mem code = r.pages(1);
	g9Map(r.g.get(), s, 0x10000, code.bus, 1, 0);
	for (int i = 0; i < 60; i++) {
		G9Mem m = r.pages(1);
		CHECK(g9Map(r.g.get(), s, 0x20000, m.bus, 1, 0) == G9_OK);
		uint32_t *p = dw(code); store(p, 0x20000, 100 + i); *p++ = BBE; *p++ = 0;
		G9Batch b = {0x10000, 24};
		CHECK(g9Submit(r.g.get(), s, &b, 1, nullptr) == G9_OK);
		CHECK(r.run()); CHECK(dw(m)[0] == 100u + i);
		g9Unmap(r.g.get(), s, 0x20000, 1); CHECK(g9Quiesce(r.g.get(), s));
		CHECK(r.sim->tlb.empty());                      // not only when the next context is loaded: the page has a new owner by then
		r.drop(m);
	}
	CHECK(r.g->st.tlb >= 60);
	g9Close(r.g.get(), s); r.drop(code); r.end();
}
static uint32_t *endless(G9Mem &m) { uint32_t *p = dw(m); *p++ = SEMA; *p++ = 1; *p++ = 0x11000; *p++ = 0; *p++ = BBE; *p++ = 0; return p; }
static void room()                              // what g9Room promises is kept, and an idle client has room for the largest job of the shared user client
{
	for (uint16_t dev : {0x5912, 0x3e92}) {         // the first needs the most commands for a job
		Rig r(dev, 0); int e; uint32_t least = ~0u, x = 1;
		G9Space *s = g9Open(r.g.get(), &e); G9Mem m = r.pages(2); g9Map(r.g.get(), s, 0x10000, m.bus, 2, 0);
		uint32_t *p = dw(m); store(p, 0x11000, 9); *p++ = BBE; *p++ = 0;
		G9Batch b[16]; for (G9Batch &y : b) y = {0x10000, 24};
		for (int i = 0; i < 700; i++) {
			x = x * 1103515245 + 12345;
			for (uint32_t n = x >> 16 & 15; n--;) { r.ops.delay(r.ops.ctx, i % 100 ? 3 : 200); g9Pump(r.g.get()); }     // mostly nearly full, sometimes empty
			if (g9Idle(r.g.get())) { const uint32_t n = g9Room(s); if (n < least) least = n; }
			if (x >> 26 & 1) g9Submit(r.g.get(), s, b, 1 + (x >> 27 & 7), nullptr);         // a smaller one between them, so that the ring's end falls into every place of a job
			uint32_t n = g9Room(s);
			if (x >> 20 & 1) n = n * (x >> 21 & 7) / 8;     // sometimes only a part of it, so that the ring's end comes at every place
			for (; n; ) { const uint32_t k = n > 16 ? 16 : n; CHECK(g9Submit(r.g.get(), s, b, k, nullptr) == G9_OK); n -= k; }
		}
		CHECK(least >= 512 + 2 && least != ~0u); CHECK(r.run()); CHECK(s->good == s->submitted);
		while (g9Submit(r.g.get(), s, b, 1, nullptr) == G9_OK)      // many small ones: the list of jobs is full before the ring is
			for (uint32_t n = g9Room(s) / 16, k = 0; k < n && n < 3; k++) CHECK(g9Submit(r.g.get(), s, b, 1, nullptr) == G9_OK);
		CHECK(s->submitted - s->completed == G9_JOBS - 1 && g9Room(s) == 0); CHECK(r.run());
		s->dead = true; CHECK(g9Room(s) == 0); s->dead = false;
		g9Close(r.g.get(), s); r.drop(m); r.end();
	}
}
static void leave()                             // a client goes in the middle of its work: at once, and nobody waits for it
{
	Rig r; int e, asked = 0; r.impatient(); r.g->limitNs = 3000000000ull;
	G9Space *s = g9Open(r.g.get(), &e), *o = g9Open(r.g.get(), &e); G9Mem m = r.pages(2), n = r.pages(2), l = r.pages(1);
	g9Map(r.g.get(), s, 0x10000, m.bus, 2, 0); g9Map(r.g.get(), s, 0x20000, l.bus, 1, 0); g9Map(r.g.get(), o, 0x10000, n.bus, 2, 0);
	endless(m); uint32_t *p = dw(m) + 64; store(p, 0x20000, 5); *p++ = BBE; p = dw(n); store(p, 0x11000, 42); *p++ = BBE; *p++ = 0;
	G9Batch bad = {0x10000, 32}, later = {0x10100, 32}, good = {0x10000, 32}; uint64_t q = 0;
	CHECK(g9Submit(r.g.get(), s, &bad, 1, nullptr) == G9_OK); CHECK(r.g->run == s);
	for (int i = 0; i < 10; i++) CHECK(g9Submit(r.g.get(), s, &later, 1, nullptr) == G9_OK);
	CHECK(g9Submit(r.g.get(), o, &good, 1, &q) == G9_OK);
	const uint64_t t = r.ops.now(r.ops.ctx); g9Leave(r.g.get(), s);
	CHECK(r.ops.now(r.ops.ctx) - t < 1000000); CHECK(s->dead && s->good == 0); CHECK(g9Submit(r.g.get(), s, &later, 1, nullptr) == G9_EDEAD);
	while (g9TryClose(r.g.get(), s) == G9_EFULL) { asked++; r.ops.delay(r.ops.ctx, 1000); }
	const uint64_t took = r.ops.now(r.ops.ctx) - t;
	CHECK(asked > 10 && took >= 200000000 && took < 260000000); CHECK(!s->open && dw(l)[0] == 0); CHECK(r.g->st.hangs == 0);
	CHECK(r.run()); CHECK(o->good == q && dw(n, 1)[0] == 42);
	// one that hasn't had its turn yet: over at once, nobody has to wait for its jobs
	G9Space *w = g9Open(r.g.get(), &e); g9Map(r.g.get(), w, 0x10000, n.bus, 2, 0); g9Submit(r.g.get(), o, &good, 1, &q); g9Submit(r.g.get(), w, &good, 1, nullptr);
	CHECK(r.g->run == o && w->completed == 0); g9Leave(r.g.get(), w); CHECK(w->completed == w->submitted && w->good == 0); CHECK(g9TryClose(r.g.get(), w) == G9_OK); CHECK(r.g->run == o); CHECK(r.run()); CHECK(o->good == q);
	// one whose work ends by itself in that time: no reset, and what waited still doesn't run
	s = g9Open(r.g.get(), &e); g9Map(r.g.get(), s, 0x10000, m.bus, 2, 0); g9Map(r.g.get(), s, 0x20000, l.bus, 1, 0);
	p = dw(m); store(p, 0x11000, 1); *p++ = BBE; *p++ = 0;
	for (int i = 0; i < 4; i++) g9Submit(r.g.get(), s, &bad, 1, nullptr);
	for (int i = 0; i < 10; i++) g9Submit(r.g.get(), s, &later, 1, nullptr);
	const uint64_t resets = r.g->st.resets, issued = s->issued; CHECK(r.g->run == s && issued < s->submitted);
	g9Leave(r.g.get(), s); CHECK(r.run()); CHECK(s->good == issued && s->completed == s->submitted); CHECK(r.g->st.resets == resets);
	CHECK(dw(l)[0] == (issued > 4 ? 5u : 0u)); CHECK(g9TryClose(r.g.get(), s) == G9_OK); CHECK(g9TryClose(r.g.get(), s) == G9_OK);
	g9Close(r.g.get(), o); r.drop(m); r.drop(n); r.drop(l); r.end();
}
static void unmapBusy()                         // unmapped while jobs that use the page still wait: they see it to the end
{
	Rig r; int e, asked = 0;
	G9Space *s = g9Open(r.g.get(), &e), *o = g9Open(r.g.get(), &e); G9Mem m = r.pages(1), t = r.pages(1), n = r.pages(2);
	g9Map(r.g.get(), s, 0x10000, m.bus, 1, 0); g9Map(r.g.get(), s, 0x20000, t.bus, 1, 0); g9Map(r.g.get(), o, 0x10000, n.bus, 2, 0);
	for (uint32_t i = 0; i < 30; i++) { uint32_t *p = dw(m) + i * 8; store(p, 0x20000 + 4 * i, 70 + i); *p++ = BBE; }
	uint32_t *p = dw(n); store(p, 0x11000, 42); *p++ = BBE; *p++ = 0;
	for (uint32_t i = 0; i < 30; i++) { G9Batch b = {0x10000 + (uint64_t)i * 32, 32}, c = {0x10000, 24}; CHECK(g9Submit(r.g.get(), s, &b, 1, nullptr) == G9_OK); CHECK(g9Submit(r.g.get(), o, &c, 1, nullptr) == G9_OK); }
	int x; while ((x = g9TryUnmap(r.g.get(), s, 0x20000, 1)) == G9_EFULL) { asked++; r.ops.delay(r.ops.ctx, 5); }
	CHECK(x == G9_OK && asked > 0 && s->good == 30); CHECK(r.sim->tlb.empty());
	for (uint32_t i = 0; i < 30; i++) CHECK(dw(t)[i] == 70 + i);
	r.drop(t);                                      // the simulated chip complains if it still reaches it
	CHECK(g9TryUnmap(r.g.get(), s, 0x20001, 1) == G9_EINVAL); CHECK(g9TryUnmap(r.g.get(), s, 0x20000, 1) == G9_OK);
	G9Batch b = {0x10000, 32}; CHECK(g9Submit(r.g.get(), s, &b, 1, nullptr) == G9_OK); CHECK(r.run()); CHECK(s->good == 31 && !s->dead);      // writes into its own scratch page
	const uint64_t told = r.g->st.tlb; CHECK(g9TryUnmap(r.g.get(), s, 0x10000, 1) == G9_OK); CHECK(r.g->st.tlb == told + 1);       // the chip is told each time (this simulated one would forget by itself after a job)
	g9Close(r.g.get(), s); g9Close(r.g.get(), o); r.drop(m); r.drop(n); r.end();
}
static void sleeps()                            // the PC sleeps and wakes up; the clients notice nothing
{
	Rig r(0x5917, 7); int e;
	G9Space *s[3]; G9Mem m[3], late = r.pages(1);
	for (int i = 0; i < 3; i++) {
		s[i] = g9Open(r.g.get(), &e); m[i] = r.pages(2); g9Map(r.g.get(), s[i], 0x10000, m[i].bus, 2, 0);
		uint32_t *p = dw(m[i]); *p++ = LRI1; *p++ = 0x2600; *p++ = 0x500u + i; *p++ = BBE; *p++ = 0;
		p = dw(m[i]) + 64; *p++ = SRM; *p++ = 0x2600; *p++ = 0x11000; *p++ = 0; *p++ = BBE; *p++ = 0;
		G9Batch b = {0x10000, 24}; CHECK(g9Submit(r.g.get(), s[i], &b, 1, nullptr) == G9_OK);
	}
	CHECK(r.run());
	for (int round = 0; round < 3; round++) {
		uint64_t q[3];
		for (int i = 0; i < 3; i++) { dw(m[i], 1)[0] = 0; G9Batch b = {0x10100, 32}; for (int k = 0; k < 8; k++) CHECK(g9Submit(r.g.get(), s[i], &b, 1, &q[i]) == G9_OK); }
		CHECK(g9Sleep(r.g.get())); CHECK(g9Sleep(r.g.get())); CHECK(g9Idle(r.g.get()));
		r.sim->powerLoss();
		// meanwhile: a job that waits, a new page, one taken away, a client that goes, one that would like to come
		G9Batch b = {0x10100, 32}; CHECK(g9Submit(r.g.get(), s[0], &b, 1, &q[0]) == G9_OK); g9Pump(r.g.get());
		CHECK(!g9Open(r.g.get(), &e) && e == G9_EFULL);
		CHECK(g9Map(r.g.get(), s[1], 0x30000, late.bus, 1, 0) == G9_OK); CHECK(g9Unmap(r.g.get(), s[1], 0x30000, 1) == G9_OK); CHECK(g9TryQuiesce(r.g.get(), s[1]) == G9_OK);
		r.sim->noPower = false;
		CHECK(g9Wake(r.g.get())); CHECK(r.run());
		for (int i = 0; i < 3; i++) { CHECK(s[i]->good == q[i] && !s[i]->dead); CHECK(dw(m[i], 1)[0] == 0x500u + i); }      // the register came through in the saved context
	}
	CHECK(g9Wake(r.g.get()));                       // awake already
	// asleep in the middle of a job that never ends, and a client that goes meanwhile
	endless(m[0]); dw(m[0], 1)[0] = 0; G9Batch b = {0x10000, 32}; CHECK(g9Submit(r.g.get(), s[0], &b, 1, nullptr) == G9_OK); CHECK(r.g->run == s[0]);
	CHECK(g9Sleep(r.g.get())); CHECK(s[0]->dead && !s[1]->dead); r.sim->powerLoss();
	CHECK(g9TryClose(r.g.get(), s[2]) == G9_OK); r.drop(m[2]);
	r.sim->noPower = false; CHECK(g9Wake(r.g.get())); CHECK(g9Leftovers(r.g.get()) == 0);
	b.va = 0x10100; dw(m[1], 1)[0] = 0; CHECK(g9Submit(r.g.get(), s[1], &b, 1, nullptr) == G9_OK); CHECK(r.run()); CHECK(dw(m[1], 1)[0] == 0x501);
	G9Space *again = g9Open(r.g.get(), &e); CHECK(again); g9Close(r.g.get(), again);
	// stopped while asleep
	CHECK(g9Sleep(r.g.get())); r.sim->powerLoss(); r.sim->noPower = false;
	r.drop(m[0]); r.drop(m[1]); r.drop(late); r.end();
	// and one that doesn't come back
	{
		Rig d; CHECK(g9Sleep(d.g.get())); d.sim->powerLoss(); d.sim->noPower = false; d.sim->wakes = false;
		CHECK(!g9Wake(d.g.get())); CHECK(d.g->lost); CHECK(!g9Open(d.g.get(), &e) && e == G9_ELOST); CHECK(!g9Sleep(d.g.get())); g9Stop(d.g.get()); CHECK(d.sim->violations == 0);
	}
}
static void noMemory()                          // any allocation may fail
{
	for (int left = 0; left < 60; left++) {
		G9Sim *sim = new G9Sim; static G9Ops real; static int n; real = sim->ops(); n = left;
		G9Ops o = real;
		o.alloc = [](void *c, uint32_t p, G9Mem *m) { return n-- > 0 && real.alloc(c, p, m); };
		o.heap = [](void *c, size_t z) -> void * { return n-- > 0 ? real.heap(c, z) : nullptr; };
		G9 *g = new G9(); G9Config c = {0x3e92, 0, GGTT_ENTRIES, BORDER_ENTRIES}; int e;
		G9Mem m = {}; real.alloc(real.ctx, 1, &m);
		if (!g9Start(g, &o, &c)) for (int i = 0; i < 3; i++) {
			G9Space *s = g9Open(g, &e);
			if (!s) { CHECK(e == G9_ENOMEM); continue; }
			const int x = g9Map(g, s, 0x1234567000 + ((uint64_t)i << 40), m.bus, 1, 0);
			CHECK(x == G9_OK || x == G9_ENOMEM);
			g9Quiesce(g, s); g9Close(g, s);
		}
		g9Stop(g); real.free(real.ctx, &m);
		CHECK(sim->allocs == 0 && sim->heaps == 0 && sim->violations == 0);
		delete g; delete sim;
	}
}

static void proofs()                            // what g9_vfio.cpp runs on a real chip, here on the simulated one
{
	for (uint16_t dev : {0x5917, 0x3e92}) {
		G9Sim sim; auto h = std::make_unique<g9proof::Proof>(); auto &p = *h; p.line = [](void *, const char *l) { puts(l); }; p.o = sim.ops(); p.cfg = {dev, 0, GGTT_ENTRIES, BORDER_ENTRIES}; p.hangNs = 30000000;
		CHECK(p.run(2) == 0); CHECK(sim.violations == 0 && sim.allocs == 0 && sim.heaps == 0); CHECK(sim.privileged >= 4 && sim.roWrites == 2);
	}
	// and they fail when they have to: a chip that doesn't answer its reset, one that isn't awake
	{ G9Sim sim; auto h = std::make_unique<g9proof::Proof>(); auto &p = *h; p.line = [](void *, const char *l) { puts(l); }; p.o = sim.ops(); p.cfg = {0x3e92, 0, GGTT_ENTRIES, BORDER_ENTRIES}; p.hangNs = 30000000; sim.wakes = false; CHECK(p.run(1) == 1); }
}

int main(int argc, char **argv)                 // names of tests: only these. "list": the names, for run.sh, which runs them side by side
{
	static const struct { const char *name; void (*fn)(); } all[] = {
#define T(f) {#f, f}
		T(startStop), T(handsOff), T(oneStore), T(apart), T(manyJobs), T(fullRing), T(hang), T(deadChip), T(rude), T(unmapped), T(room), T(leave), T(unmapBusy), T(sleeps), T(noMemory), T(proofs),
	};
	const bool list = argc == 2 && !strcmp(argv[1], "list");
	int ran = 0;
	for (auto &t : all) {
		if (list) { puts(t.name); ran++; continue; }
		bool want = argc < 2;
		for (int i = 1; i < argc; i++) want = want || !strcmp(argv[i], t.name);
		if (!want) continue;
		const int was = failed, p = passed;
		t.fn();
		ran++;
		printf("%s %s: %d checks, %d failed\n", failed == was ? "ok    " : "FAILED", t.name, passed - p + failed - was, failed - was);
	}
	return failed || !ran;
}
