// The core against the strict model, through g9.h only: every item of SPEC.md stage 1.
// Each test also fails on any complaint of the model, on memory left behind and on a touched display entry.
// SPDX-License-Identifier: MIT
#include "g9_sim.h"
#include <memory>
#include <random>

using namespace g9sim;

namespace {

int checks, bad, failedTests;
bool tlbRegOnly, slowSave, measured;    // this run's kind of chip
bool withIrq;                           // every test with the completion interrupt and a listening owner
const char *plant;                      // G9_PLANT: a fault put into the core's register accesses, which the irq_ tests must catch

// A test that names no chip gets the run's: the measured one is that Coffee Lake, the display's part as the report had ours begin
Config kindConfig() {
	Config c;
	if (measured) { c.device = 0x3e92; c.revision = 0; c.border = 65536; }
	c.interrupts = withIrq;
	return c;
}

// Faults of the kind a core could have, made from outside it: what it reads and writes is changed on the way
struct Plant {
	static uint32_t (*rd)(void *, uint32_t);
	static void (*wr)(void *, uint32_t, uint32_t);
	static bool hung;                   // a reset of a busy engine has gone by
	static const char *phase;           // "sleep", "stop" or ""
	static bool is(const char *n) { return plant && !strcmp(plant, n); }
	static uint32_t read(void *c, uint32_t r) {
		uint32_t v = rd(c, r);
		if (is("iir-clear-first") && r == 0x44308) { wr(c, r, v & 0xffff); v = rd(c, r); }
		return v;
	}
	static void write(void *c, uint32_t r, uint32_t v) {
		if (is("iir-kept") && r == 0x44308) return;
		if (is("blitter-half") && (r == 0x44304 || r == 0x4430c)) v &= 0xffff;
		if (r == 0x941c && !((Chip *)c)->engineIdle()) hung = true;
		if (is("no-rearm") && hung && ((r == 0x4430c && (v & 0xffff)) || (r == 0x44304 && (v & 0xffff) != 0xffff))) return;
		if (((is("sleep-armed") && !strcmp(phase, "sleep")) || (is("stop-armed") && !strcmp(phase, "stop"))) &&
		    ((r == 0x4430c && !(v & 0xffff)) || (r == 0x44304 && (v & 0xffff) == 0xffff))) return;
		wr(c, r, v);
	}
	static void put(Chip &on) {
		if (!plant) return;
		hung = false;
		phase = "";
		rd = on.ops.rd;
		wr = on.ops.wr;
		on.ops.rd = read;
		on.ops.wr = write;
	}
};
uint32_t (*Plant::rd)(void *, uint32_t);
void (*Plant::wr)(void *, uint32_t, uint32_t);
bool Plant::hung;
const char *Plant::phase = "";
#define CHECK(x) do { checks++; if (!(x)) { bad++; if (bad < 8) printf("  line %d: %s\n", __LINE__, #x); } } while (0)

// H.1, F.L16: the ids the notes have
struct Id { uint16_t id; uint8_t family, gt; };
const Id ids[] = {
#define S(i, g) { i, G9_SKL, g },
#define K(i, g) { i, G9_KBL, g },
#define F(i, g) { i, G9_CFL, g },
#define C(i, g) { i, G9_CML, g },
	S(0x1902, 1) S(0x1906, 1) S(0x190b, 1) S(0x1912, 2) S(0x1916, 2) S(0x191b, 2) S(0x191d, 2) S(0x191e, 2) S(0x1923, 3) S(0x1926, 3) S(0x1927, 3)
	S(0x192d, 3) S(0x193b, 4) S(0x193d, 4)
	K(0x5902, 1) K(0x5906, 1) K(0x5912, 2) K(0x5916, 2) K(0x591a, 2) K(0x591b, 2) K(0x591d, 2) K(0x591e, 2) K(0x5926, 3) K(0x5927, 3) K(0x591c, 2) K(0x87c0, 2)
	F(0x3e9c, 1) F(0x3e93, 1) F(0x3e90, 1) F(0x3e99, 1) F(0x3e91, 2) F(0x3e92, 2) F(0x3e94, 2) F(0x3e96, 2) F(0x3e98, 2) F(0x3e9a, 2) F(0x3e9b, 2)
	F(0x3ea5, 3) F(0x3ea6, 3) F(0x3ea8, 3) F(0x3ea9, 2) F(0x87ca, 2) F(0x3ea1, 1) F(0x3ea4, 1) F(0x3ea0, 2) F(0x3ea3, 2) F(0x3ea2, 3)
	C(0x9b41, 2) C(0x9b21, 1) C(0x9bca, 2) C(0x9bcc, 2) C(0x9bc4, 2) C(0x9bc5, 2) C(0x9bc6, 2) C(0x9bc8, 2) C(0x9be6, 2) C(0x9bf6, 2)
	C(0x9baa, 1) C(0x9bac, 1) C(0x9ba4, 1) C(0x9ba8, 1)
#undef S
#undef K
#undef F
#undef C
};

struct Env {
	Chip chip;
	G9Config cfg;
	G9 *h = nullptr;
	bool lost = false;                  // the test makes the chip stop answering: memory stays
	explicit Env(const Config &c = kindConfig()) : chip(c), cfg(chip.g9cfg()) {
		chip.tlbRegOnly = tlbRegOnly;
		chip.slowSave = slowSave;
		if (measured) chip.asMeasured();
		Plant::put(chip);
	}
	bool wake = false;                  // the handler has asked for the pump
	uint64_t ours = 0;                  // interrupts the core called its own
	// the owner of the line (SPEC D20): master off, the core's call, master on, wake the pump
	void listen() {
		chip.onEdge = [this] {
			chip.setMaster(false);
			if (h && g9Interrupt(h)) { wake = true; ours++; }
			chip.setMaster(true);
		};
		chip.setMaster(true);
	}
	void deaf() { chip.setMaster(false); chip.onEdge = nullptr; }
	bool start() {
		int err = 0;
		chip.call();
		h = g9Start(&chip.ops, &cfg, &err);
		CHECK(h != nullptr);
		if (!h) printf("  g9Start: %d (%s)\n", err, chip.lastLog.c_str());
		if (h && cfg.interrupts) listen();
		return h;
	}
	void pump(uint32_t us = 20) { chip.call(); g9Pump(h); chip.idle(us); }
	int stop() { deaf(); chip.call(); Plant::phase = "stop"; int r = g9Stop(h); Plant::phase = ""; h = nullptr; return r; }
	bool sleep() { chip.call(); Plant::phase = "sleep"; bool ok = g9Sleep(h); Plant::phase = ""; return ok; }
	~Env() {
		if (h) {
			int r = stop();
			CHECK(r == (lost ? G9_ELOST : G9_OK));
		}
		if (!lost) {
			CHECK(chip.liveDma() == 0);
			CHECK(chip.liveHeap() == 0);
			CHECK(chip.engineIdle());
		}
		CHECK(chip.displayIntact());
		for (size_t i = 0; i < chip.violations.size() && i < 6; i++) printf("  chip: %s\n", chip.violations[i].c_str());
		CHECK(chip.violations.empty());
	}
};

constexpr uint64_t BATCH = 0x100000, DATA = 0x200000;
constexpr int SLOTS = 64;

// A client with 64 batch buffers of 64 bytes... one page each to keep it simple, made when first used
struct Cl {
	Env &e;
	G9Client *c = nullptr;
	std::map<uint64_t, Buf> pages;
	int slot = 0;
	uint64_t last = 0;
	Cl(Env &env, bool open = true) : e(env) {
		if (!open) return;
		int err = 0;
		e.chip.call();
		c = g9Open(e.h, &err);
		CHECK(c != nullptr);
	}
	int mapBuf(uint64_t va, const Buf &b, uint32_t flags = 0) {
		e.chip.call();
		return g9Map(e.h, c, va, &b.bus, 1, flags);
	}
	Buf map(uint64_t va, uint32_t flags = 0) {
		Buf b = e.chip.page();
		int r = mapBuf(va, b, flags);
		CHECK(r == G9_OK);
		pages[va] = b;
		return b;
	}
	G9Batch make(const Cmds &k) {
		uint64_t va = BATCH + (uint64_t)(slot++ % SLOTS) * PAGE;
		if (!pages.count(va)) map(va);
		memcpy(pages[va].cpu, k.d.data(), k.d.size() * 4);
		return { va, (uint32_t)k.d.size() * 4 };
	}
	G9Batch loop() {                    // a batch that never ends
		uint64_t va = BATCH + (uint64_t)(slot % SLOTS) * PAGE;
		Cmds k;
		k.start(va).noop();
		return make(k);
	}
	int submit(const std::vector<G9Batch> &b) {
		uint64_t seq = 0;
		e.chip.call();
		int r = g9Submit(e.h, c, b.data(), (uint32_t)b.size(), &seq);
		if (r == G9_OK) { CHECK(seq == last + 1); last = seq; }
		return r;
	}
	bool run(const Cmds &k) { return submit({ make(k) }) == G9_OK; }
	bool store(uint64_t va, uint32_t v) { Cmds k; k.store(va, v).end(); return run(k); }
	uint64_t finished() const { return g9Finished(c); }
	uint64_t ended() const { return g9Ended(c); }
	// pumps until every job sent has finished
	bool wait(uint32_t ms = 500) {
		uint64_t end = e.chip.time() + ms * 1000000ull;
		while (finished() < last && !g9Dead(c) && !g9Lost(e.h) && e.chip.time() < end) e.pump();
		return finished() == last;
	}
	int unmap(uint64_t va, uint64_t n = 1) {
		int r = G9_EAGAIN;
		for (int i = 0; i < 20000 && r == G9_EAGAIN; i++) {
			e.chip.call();
			r = g9TryUnmap(e.h, c, va, n);
			if (r == G9_EAGAIN) e.pump(50);
		}
		if (r == G9_OK)
			for (uint64_t p = 0; p < n; p++) {
				auto i = pages.find(va + p * PAGE);
				if (i != pages.end()) { e.chip.release(i->second.bus); pages.erase(i); }
			}
		return r;
	}
	int close() {
		int r = G9_EAGAIN;
		for (int i = 0; i < 20000 && r == G9_EAGAIN; i++) {
			e.chip.call();
			r = g9TryClose(e.h, c);
			if (r == G9_EAGAIN) e.pump(50);
		}
		if (r == G9_OK) {
			for (auto &p : pages) e.chip.release(p.second.bus);
			pages.clear();
			c = nullptr;
		}
		return r;
	}
};

bool pumpUntilDead(Cl &a, uint32_t ms = 3000) {
	uint64_t end = a.e.chip.time() + ms * 1000000ull;
	while (!g9Dead(a.c) && !g9Lost(a.e.h) && a.e.chip.time() < end) a.e.pump(200);
	return g9Dead(a.c);
}
void limit(Env &e, uint64_t ms) { e.chip.call(); g9SetLimit(e.h, ms * 1000000); }

// ---- the tests ----
void probe_table() {
	for (auto &i : ids) {
		const G9Chip *c = g9Probe(i.id);
		CHECK(c && c->device == i.id && c->family == i.family && c->gt == i.gt && c->name);
	}
	for (uint32_t d = 0; d < 0x10000; d++) {
		if (!g9Probe((uint16_t)d)) continue;
		bool listed = false;
		for (auto &i : ids) listed |= i.id == d;
		CHECK(listed);
	}
	CHECK(g9Entries(0) == 0);                       // H.5: bits 7:6
	CHECK(g9Entries(1 << 6) == 262144);
	CHECK(g9Entries(2 << 6) == 524288);
	CHECK(g9Entries(3 << 6 | 0xff05) == 1048576);
}

void unknown_chip_untouched() {
	for (uint16_t d : { 0x0000, 0x0162, 0x0a16, 0x1616, 0x3185, 0x8a52, 0xffff }) {
		Env e;
		e.cfg.device = d;
		int err = 0;
		e.chip.call();
		G9 *h = g9Start(&e.chip.ops, &e.cfg, &err);
		CHECK(!h && err != 0);
		CHECK(e.chip.regReads + e.chip.regWrites + e.chip.pteWrites == 0);
	}
	Env e;
	e.cfg.entries = 0;
	int err = 0;
	e.chip.call();
	CHECK(!g9Start(&e.chip.ops, &e.cfg, &err) && err != 0);
	e.cfg = e.chip.g9cfg();
	e.cfg.border = e.cfg.entries;                   // the display has it all
	e.chip.call();
	CHECK(!g9Start(&e.chip.ops, &e.cfg, &err) && err != 0);
	CHECK(e.chip.pteWrites == 0);
}

void start_stop_nothing_left() {
	Env e;
	for (int round = 0; round < 3; round++) {
		if (!e.start()) return;
		CHECK(g9Idle(e.h) && !g9Lost(e.h));
		CHECK(e.stop() == G9_OK);
		CHECK(e.chip.liveDma() == 0 && e.chip.liveHeap() == 0 && e.chip.engineIdle());
	}
}

void one_job() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	Buf d = a.map(DATA);
	CHECK(a.ended() == 0 && a.finished() == 0 && !g9Dead(a.c));
	CHECK(a.store(DATA, 11) && a.wait());
	CHECK(d.cpu[0] == 11 && a.ended() == 1);
	CHECK(a.store(DATA + 4, 12) && a.wait());
	CHECK(d.cpu[1] == 12);
	Cmds k;
	k.store(DATA + 8, 13).end();
	G9Batch b = a.make(k);
	CHECK(a.submit(std::vector<G9Batch>(16, b)) == G9_OK && a.wait());
	CHECK(a.submit(std::vector<G9Batch>(17, b)) == G9_EINVAL);
	CHECK(a.submit(std::vector<G9Batch>()) == G9_EINVAL);
	for (int i = 0; i < 1000 && !g9Idle(e.h); i++) e.pump(20);      // the job is done before its context is saved
	CHECK(g9Idle(e.h));
	G9Stats s{};
	g9GetStats(e.h, &s);
	CHECK(s.jobs == 3 && s.hangs == 0 && s.statusEntries > 0);
	CHECK(a.close() == G9_OK);
}

void room_514_batches() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	a.map(DATA);
	CHECK(g9Room(a.c) >= G9_IDLE_ROOM);
	Cmds k;
	k.store(DATA, 1).end();
	G9Batch b = a.make(k);
	uint32_t left = G9_IDLE_ROOM;
	while (left) {
		uint32_t n = left < 16 ? left : 16;
		CHECK(a.submit(std::vector<G9Batch>(n, b)) == G9_OK);
		left -= n;
	}
	CHECK(a.wait(2000));
	CHECK(g9Room(a.c) >= G9_IDLE_ROOM);
	CHECK(e.chip.count("client-batch") == G9_IDLE_ROOM);
}

void ring_wraps() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	Buf d = a.map(DATA);
	Cmds k;
	k.store(DATA, 7).end();
	G9Batch b = a.make(k);
	for (int i = 0; i < 2500; i++) {
		int r;
		while ((r = a.submit(std::vector<G9Batch>(1 + i % 16, b))) == G9_EAGAIN) e.pump();
		if (r != G9_OK) { CHECK(r == G9_OK); return; }
		if (i % 7 == 0) e.pump(5);
	}
	CHECK(a.wait(5000));
	CHECK(e.chip.count("ring-wrap") >= 2);
	CHECK(d.cpu[0] == 7);
}

void clients_127_take_turns() {
	Env e;
	if (!e.start()) return;
	Cl gate(e);
	Buf g = gate.map(DATA);
	std::vector<std::unique_ptr<Cl>> cl;
	std::vector<Buf> d;
	for (int i = 0; i < 126; i++) {
		cl.emplace_back(new Cl(e));
		if (!cl.back()->c) return;
		d.push_back(cl.back()->map(DATA));
	}
	Cmds w;
	w.waitFor(DATA, 1).end();
	CHECK(gate.run(w));
	for (int j = 1; j <= 4; j++)
		for (int i = 0; i < 126; i++) CHECK(cl[i]->store(DATA + 4 * j, 1000 * j + i));
	g.cpu[0] = 1;
	bool fair = true, all = false;
	for (int step = 0; step < (slowSave ? 4000000 : 100000) && !all; step++) {   // 504 turns, each with a slow save
		e.pump(2);
		uint64_t least = 4, most = 0;
		for (auto &c : cl) { least = std::min(least, c->finished()); most = std::max(most, c->finished()); }
		if (most >= 2 && least == 0) fair = false;      // SPEC D1: no second job before every waiting client had its first
		all = least == 4;
	}
	CHECK(all);
	CHECK(fair);
	for (int i = 0; i < 126; i++)
		for (int j = 1; j <= 4; j++) CHECK(d[i].cpu[j] == 1000u * j + i);
	for (int i = 0; i < 126; i += 2) CHECK(cl[i]->close() == G9_OK);
}

void a_flood_does_not_starve() {
	Env e;
	if (!e.start()) return;
	Cl a(e), b(e);
	a.map(DATA);
	b.map(DATA);
	Cmds k;
	k.store(DATA, 1).end();
	G9Batch x = a.make(k);
	for (int i = 0; i < 32; i++) CHECK(a.submit(std::vector<G9Batch>(16, x)) == G9_OK);
	CHECK(b.store(DATA, 2));
	for (int i = 0; i < 100000 && b.finished() < 1; i++) e.pump(1);
	CHECK(b.finished() == 1);
	CHECK(a.finished() < a.last);
	CHECK(a.wait(2000));
}

void isolation_between_clients() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	Cl a(e);
	Buf secret = a.map(DATA + 0x10000);
	secret.cpu[0] = 0x5ec2e7;
	CHECK(a.store(DATA + 0x10004, 1) && a.wait());
	{                                                   // writes the other's address
		Cl b(e);
		b.map(DATA);
		CHECK(b.store(DATA + 0x10000, 0xbad));
		for (int i = 0; i < 500; i++) e.pump(200);
		CHECK(secret.cpu[0] == 0x5ec2e7);
		CHECK(b.close() == G9_OK);
	}
	{                                                   // reads it: goes on only if it saw the secret
		Cl b(e);
		Buf d = b.map(DATA);
		Cmds k;
		k.waitFor(DATA + 0x10000, 0x5ec2e7).store(DATA, 1).end();
		CHECK(b.run(k));
		for (int i = 0; i < 500; i++) e.pump(200);
		CHECK(d.cpu[0] == 0);
		CHECK(b.close() == G9_OK);
	}
	CHECK(a.store(DATA + 0x10004, 2) && a.wait());
	CHECK(secret.cpu[1] == 2 && !g9Dead(a.c));
}

void isolation_from_global_space_and_privilege() {
	Env e;
	if (!e.start()) return;
	Cl b(e);
	Buf d = b.map(DATA);
	Cmds k;
	k.store(0x1000, 0xbad, true)                        // the display's memory
	 .store((uint64_t)e.cfg.border * PAGE, 0xbad, true)
	 .lri(R_HWS_PGA, 0).lri(R_GDRST, 1).lri(R_GFX_MODE, 0x80000000).lri(R_NONPRIV, R_GDRST).lri(R_ELSP, 0).lri(R_FAULT, 0)
	 .arb(false).pipe(1u << 24 | 1u << 14 | 1u << 20, 0x1000, 0xbad).store(DATA, 5).end();
	uint64_t before = e.chip.count("dropped-privileged");
	CHECK(b.run(k) && b.wait());
	CHECK(d.cpu[0] == 5);
	CHECK(e.chip.count("dropped-privileged") >= before + 8);
	// a chained batch can't leave the client's space
	Cmds child;
	child.store(DATA + 4, 6).end();
	G9Batch c = b.make(child);
	Cmds chain;
	chain.start(c.va, false).noop();
	CHECK(b.run(chain) && b.wait());
	CHECK(d.cpu[1] == 6);
	Cl a(e);
	Buf x = a.map(DATA);
	CHECK(a.store(DATA, 9) && a.wait() && x.cpu[0] == 9);
}

void read_only_and_uncached() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	Cl a(e);
	Buf ro = a.map(DATA, G9_MAP_READONLY), uc = a.map(DATA + PAGE, G9_MAP_UNCACHED), wb = a.map(DATA + 2 * PAGE);
	ro.cpu[0] = 77;
	Cmds k;
	k.waitFor(DATA, 77).store(DATA + PAGE, 1).store(DATA + 2 * PAGE, 2).end();
	CHECK(a.run(k) && a.wait());
	CHECK(uc.cpu[0] == 1 && wb.cpu[0] == 2);
	CHECK(e.chip.typeOf(uc.bus) == 0);                  // F.L10
	CHECK(e.chip.typeOf(wb.bus) == 3);
	CHECK(a.store(DATA, 0xbad));
	for (int i = 0; i < 500; i++) e.pump(200);
	CHECK(ro.cpu[0] == 77);
}

void map_errors() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	Buf p[3] = { e.chip.page(), e.chip.page(), e.chip.page() };
	uint64_t bus[3] = { p[0].bus, p[1].bus, p[2].bus };
	auto map = [&](uint64_t va, uint64_t n, uint32_t f = 0) { e.chip.call(); return g9Map(e.h, a.c, va, bus, n, f); };
	const uint64_t top = 1ull << 48;
	CHECK(map(0x1001, 1) == G9_EINVAL);
	CHECK(map(0x1800, 1) == G9_EINVAL);
	CHECK(map(top, 1) == G9_EINVAL);
	CHECK(map(top - PAGE, 2) == G9_EINVAL);
	CHECK(map(0xfffffffffffff000ull, 1) == G9_EINVAL);
	CHECK(map(0xfffffffffffff000ull, 2) == G9_EINVAL);
	CHECK(map(PAGE, 1ull << 52) == G9_EINVAL);           // the length in bytes wraps; bus must not be read past its end
	CHECK(map(PAGE, UINT64_MAX) == G9_EINVAL);
	CHECK(map(PAGE, 1, 4) == G9_EINVAL);
	CHECK(map(0x40000000 + PAGE, 1) == G9_OK);
	CHECK(map(0x40000000 + PAGE, 1) < 0);                // double
	CHECK(map(0x40000000, 2) < 0);                       // overlaps at its end: nothing of it stays
	CHECK(map(0x40000000, 1) == G9_OK);
	CHECK(map(0x40000000 + PAGE, 3) < 0);                // at its start
	bus[0] = p[2].bus;
	CHECK(map(0x40000000 + 2 * PAGE, 1) == G9_OK);
	CHECK(a.unmap(0x40000000, 3) == G9_OK);
	CHECK(map(0x40000000, 3) == G9_OK);
	// the last page there is
	Buf last = a.map(top - PAGE);
	CHECK(a.store(top - PAGE, 0x70b) && a.wait());
	CHECK(last.cpu[0] == 0x70b);
}

void out_of_memory_everywhere() {
	uint64_t n = 0;
	for (; n < 3000; n++) {
		Env e;
		e.chip.failAt = n;
		int err = 0;
		e.chip.call();
		e.h = g9Start(&e.chip.ops, &e.cfg, &err);
		if (!e.h) {
			CHECK(err == G9_ENOMEM);
			CHECK(e.chip.liveDma() == 0 && e.chip.liveHeap() == 0);
		} else {
			std::unique_ptr<Cl> c[2];
			for (auto &x : c) {
				x.reset(new Cl(e, false));
				e.chip.call();
				x->c = g9Open(e.h, &err);
				if (!x->c) {
					CHECK(err == G9_ENOMEM);
					e.chip.call();
					x->c = g9Open(e.h, &err);
				}
				CHECK(x->c != nullptr);
				if (!x->c) return;
				// far apart: every level of the tables is needed
				for (uint64_t va : std::initializer_list<uint64_t>{ BATCH, DATA, 0x40000000, 0x8000000000 }) {
					Buf b = e.chip.page();
					int r = x->mapBuf(va, b);
					if (r == G9_ENOMEM) r = x->mapBuf(va, b);      // all or nothing: once more works
					CHECK(r == G9_OK);
					x->pages[va] = b;
				}
				Cmds k;
				k.store(DATA, 3).end();
				G9Batch bt = x->make(k);
				int r = x->submit({ bt });
				if (r == G9_ENOMEM) r = x->submit({ bt });
				CHECK(r == G9_OK && x->wait());
				CHECK(x->pages[DATA].cpu[0] == 3);
				CHECK(x->unmap(0x8000000000ull) == G9_OK);
			}
			int r = c[0]->close();
			if (r == G9_ENOMEM) r = c[0]->close();
			CHECK(r == G9_OK);
		}
		if (!e.chip.failed) break;
		if (bad) { printf("  at allocation %llu\n", (unsigned long long)n); break; }
	}
	CHECK(n < 3000);
	CHECK(n > 5);
}

void unmap_while_jobs_run() {
	Env e;
	if (!e.start()) return;
	limit(e, 500);
	Cl a(e);
	Buf x = a.map(DATA), g = a.map(DATA + PAGE);
	CHECK(a.store(DATA, 1) && a.wait());                // the TLB has the page now
	Cmds k;
	k.waitFor(DATA + PAGE, 1).store(DATA, 2).end();
	CHECK(a.run(k));
	for (int i = 0; i < 20; i++) e.pump();
	e.chip.call();
	CHECK(g9TryUnmap(e.h, a.c, DATA, 1) == G9_EAGAIN);
	g.cpu[0] = 1;
	CHECK(a.unmap(DATA) == G9_OK);                      // releases the page: any later access is caught
	CHECK(x.cpu[0] == 2 && a.wait());
	CHECK(a.store(DATA, 3));                            // the address is gone
	for (int i = 0; i < 100; i++) e.pump(10000);
	CHECK(x.cpu[0] == 2);
}

void unmap_with_an_idle_engine_and_others_running() {
	Env e;
	if (!e.start()) return;
	limit(e, 500);
	Cl a(e), b(e);
	Buf x = a.map(DATA);
	CHECK(a.store(DATA, 1) && a.wait());
	CHECK(a.unmap(DATA) == G9_OK);
	Buf y = a.map(DATA);                                // the same address, another page
	CHECK(a.store(DATA, 2) && a.wait());
	CHECK(x.cpu[0] == 1 && y.cpu[0] == 2);
	Buf g = b.map(DATA);
	Cmds k;
	k.waitFor(DATA, 1).end();
	CHECK(b.run(k));
	for (int i = 0; i < 10; i++) e.pump();
	int r = G9_EAGAIN;
	for (int i = 0; i < 100 && r == G9_EAGAIN; i++) { e.chip.call(); r = g9TryUnmap(e.h, a.c, DATA, 1); e.pump(); }
	g.cpu[0] = 1;
	if (r == G9_EAGAIN) r = a.unmap(DATA);
	else if (r == G9_OK) { e.chip.release(y.bus); a.pages.erase(DATA); }
	CHECK(r == G9_OK && b.wait());
}

// Registers a client's batch may write: nobody else sees what it left (SPEC 9; H.7, H.10)
void nothing_leaks_in_registers() {
	Env e;
	if (!e.start()) return;
	const uint32_t regs[] = { 0x2600, 0x2604, 0x2678, 0x7000, 0x7004, 0x7008, 0x7034, 0xe400, 0x2400, 0x2500, 0x5280, 0x2300, 0x2310,
	                          0x20c0, 0xb118, 0x2b00, 0x91b8, 0x91c4 };
	const int n = sizeof regs / sizeof *regs;
	auto look = [&](Cl &c) {
		Cmds k;
		for (int i = 0; i < n; i++) k.srm(regs[i], DATA + 4 * i);
		k.end();
		CHECK(c.run(k) && c.wait());
		return std::vector<uint32_t>(c.pages[DATA].cpu, c.pages[DATA].cpu + n);
	};
	Cl first(e), old(e);
	first.map(DATA);
	old.map(DATA);
	std::vector<uint32_t> fresh = look(first), mine = look(old);
	Cl w(e);
	w.map(DATA);
	Cmds k;
	for (int i = 0; i < n; i++) k.lri(regs[i], regs[i] >= 0x7000 && regs[i] <= 0x7008 ? 0xffff5a5a : regs[i] == 0x20c0 ? 0x00200020 : 0x5a5a5a5a);
	k.end();
	CHECK(w.run(k) && w.wait());
	Cl late(e);
	late.map(DATA);
	std::vector<uint32_t> a = look(late), b = look(old);
	for (int i = 0; i < n; i++) {
		CHECK(a[i] == fresh[i]);
		CHECK(b[i] == mine[i]);
		if (a[i] != fresh[i] || b[i] != mine[i]) printf("  register %x leaks\n", regs[i]);
	}
	// its own stay
	Cmds own;
	own.lri(0x2600, 0x1234).end();
	CHECK(w.run(own) && w.wait());
	CHECK(look(old)[0] == mine[0]);
	CHECK(look(w)[0] == 0x1234);
}

void a_hang_among_innocents() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	Cl b(e), c(e);
	Buf bd = b.map(DATA), cd = c.map(DATA);
	Cmds set;
	set.lri(0x2600, 0xb0b).end();
	CHECK(b.run(set) && b.wait());
	for (int round = 0; round < 2; round++) {
		Cl a(e);
		Buf ad = a.map(DATA);
		CHECK(a.submit({ a.loop() }) == G9_OK);
		CHECK(a.store(DATA, 1));
		CHECK(a.store(DATA, 2));
		CHECK(b.store(DATA + 4, 10 + round));
		CHECK(c.store(DATA + 4, 20 + round));
		CHECK(pumpUntilDead(a));
		CHECK(b.wait() && c.wait());
		CHECK(!g9Dead(b.c) && !g9Dead(c.c) && !g9Lost(e.h));
		CHECK(bd.cpu[1] == 10u + round && cd.cpu[1] == 20u + round);
		CHECK(ad.cpu[0] == 0 && a.finished() == 0 && a.ended() >= 1);
		CHECK(a.store(DATA, 3) == false);
		e.chip.call();
		uint64_t seq;
		G9Batch x{ BATCH, 8 };
		CHECK(g9Submit(e.h, a.c, &x, 1, &seq) == G9_EDEAD);
		CHECK(a.close() == G9_OK);
	}
	Cmds get;
	get.srm(0x2600, DATA + 8).end();
	CHECK(b.run(get) && b.wait());
	CHECK(bd.cpu[2] == 0xb0b);                          // its state survived the resets
	G9Stats s{};
	g9GetStats(e.h, &s);
	CHECK(s.hangs == 2 && s.resets >= 2);
}

void long_jobs_under_the_limit() {
	Env e;
	if (!e.start()) return;
	limit(e, 50);
	Cl a(e);
	Buf g = a.map(DATA);
	Cmds k;
	k.waitFor(DATA, 1).end();
	CHECK(a.run(k));
	for (int i = 0; i < 100; i++) e.pump(300);          // 30 ms
	g.cpu[0] = 1;
	CHECK(a.wait() && !g9Dead(a.c));
	g.cpu[0] = 0;
	CHECK(a.run(k));
	CHECK(pumpUntilDead(a, 500));
}

void hang_while_closing_and_leaving() {
	for (int leave = 0; leave < 2; leave++) {
		Env e;
		if (!e.start()) return;                         // the limit stays 2 s: leaving ends it sooner
		Cl a(e), b(e);
		Buf ad = a.map(DATA), bd = b.map(DATA);
		CHECK(a.submit({ a.loop() }) == G9_OK);
		CHECK(a.store(DATA, 1));
		for (int i = 0; i < 10; i++) e.pump();
		CHECK(b.store(DATA, 2));
		uint64_t at = e.chip.time();
		e.chip.call();
		if (leave) {
			g9Leave(e.h, a.c);
			CHECK(e.chip.time() - at < 5000000);
			CHECK(b.wait(600));
		} else {
			int r = g9TryClose(e.h, a.c);
			CHECK(r == G9_EAGAIN);
			CHECK(e.chip.time() - at < 5000000);
			CHECK(a.close() == G9_OK);
			CHECK(b.wait(600));
		}
		CHECK(e.chip.time() - at < 600000000);
		CHECK(bd.cpu[0] == 2 && ad.cpu[0] == 0);
	}
}

void stop_with_work_under_way() {
	Env e;
	if (!e.start()) return;
	Cl a(e), b(e);
	a.map(DATA);
	b.map(DATA);
	CHECK(a.submit({ a.loop() }) == G9_OK);
	CHECK(b.store(DATA, 1));
	for (int i = 0; i < 10; i++) e.pump();
	CHECK(e.stop() == G9_OK);
}

void a_chip_that_is_not_there() {
	Env e;
	e.chip.allOnes = true;
	int err = 0;
	e.chip.call();
	CHECK(!g9Start(&e.chip.ops, &e.cfg, &err) && err != 0);
	CHECK(e.chip.liveDma() == 0 && e.chip.liveHeap() == 0);
}

// 0: never ready for reset, 1: the reset never completes, 2: all ones from now on
void chip_stops_answering(int how) {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	e.lost = true;
	Cl a(e), b(e);
	a.map(DATA);
	b.map(DATA);
	CHECK(a.submit({ a.loop() }) == G9_OK);
	CHECK(b.store(DATA, 1));
	for (int i = 0; i < 10; i++) e.pump();
	if (how == 0) e.chip.neverReady = true;
	else if (how == 1) e.chip.resetStuck = true;
	else e.chip.allOnes = true;
	for (int i = 0; i < 5000 && !g9Lost(e.h); i++) e.pump(1000);
	CHECK(g9Lost(e.h));
	e.chip.call();
	CHECK(g9TryUnmap(e.h, a.c, DATA, 1) == G9_ELOST);
	uint64_t seq;
	G9Batch x{ BATCH, 8 };
	e.chip.call();
	int r = g9Submit(e.h, b.c, &x, 1, &seq);
	CHECK(r == G9_ELOST || r == G9_EDEAD);
	e.chip.call();
	g9TryClose(e.h, a.c);                               // whatever it says, the model watches what gets freed
}
void never_ready_for_reset() { chip_stops_answering(0); }
void reset_never_completes() { chip_stops_answering(1); }
void chip_vanishes() { chip_stops_answering(2); }

void sleep_and_wake() {
	Env e;
	if (!e.start()) return;
	std::vector<std::unique_ptr<Cl>> cl;
	std::vector<Buf> d;
	for (int i = 0; i < 4; i++) {
		cl.emplace_back(new Cl(e));
		d.push_back(cl.back()->map(DATA));
	}
	for (int round = 0; round < 4; round++) {
		if (round)
			for (int j = 0; j < 8; j++)
				for (auto &c : cl) CHECK(c->store(DATA + 4 * j, round * 100 + j));
		e.chip.call();
		uint64_t at = e.chip.time();
		bool ok = g9Sleep(e.h);
		CHECK(ok);
		CHECK(e.chip.time() - at < 1500000000ull);
		if (!ok) return;
		e.chip.powerLoss();
		e.chip.idle(1000);
		CHECK(g9Wake(e.h));
		for (int i = 0; i < 4; i++) {
			CHECK(cl[i]->wait(2000));
			if (round)
				for (int j = 0; j < 8; j++) CHECK(d[i].cpu[j] == (uint32_t)(round * 100 + j));
		}
	}
	for (auto &c : cl) CHECK(c->store(DATA, 9) && c->wait());
}

void status_buffer_wraps() {
	Env e;
	if (!e.start()) return;
	Cl a(e), b(e);
	Buf x = a.map(DATA), y = b.map(DATA);
	for (uint32_t i = 1; i <= 40; i++) {
		CHECK(a.store(DATA, i));
		if (i % 3) CHECK(b.store(DATA, i));
		if (i % 2) CHECK(a.wait() && b.wait());
	}
	CHECK(a.wait() && b.wait());
	CHECK(x.cpu[0] == 40 && y.cpu[0] == 40);
	G9Stats s{};
	g9GetStats(e.h, &s);
	CHECK(s.statusEntries > 30);
}

void one_chip(const Id &i, uint8_t revision) {
	Config c;
	c.device = i.id;
	c.revision = revision;
	c.slices = i.gt == 3 ? 3 : i.gt == 4 ? 7 : 1;       // F.L14 fuses
	c.subslicesOff = i.gt == 1 ? 0xc : 8;
	for (auto &x : c.euOff) x = i.gt == 1 ? 0xc0 : 0;
	Env e(c);
	int before = bad;
	if (e.start()) {
		Cl a(e), b(e);
		Buf x = a.map(DATA), y = b.map(DATA);
		CHECK(a.store(DATA, 1) && b.store(DATA, 2) && a.wait() && b.wait());
		CHECK(x.cpu[0] == 1 && y.cpu[0] == 2);
	}
	if (bad != before) printf("  chip %04x revision %u\n", i.id, revision);
}
void every_chip_and_stepping() {
	for (auto &i : ids) {
		one_chip(i, i.family == G9_SKL ? 7 : i.family == G9_KBL ? 4 : i.family == G9_CFL ? 0 : 2);
		if (bad) return;
	}
	for (uint8_t r : { 6, 9, 0xa }) one_chip({ 0x1912, G9_SKL, 2 }, r);        // H.1 steppings
	for (uint8_t r : { 2, 6 }) one_chip({ 0x5916, G9_KBL, 2 }, r);
	for (uint8_t r : { 1, 2 }) one_chip({ 0x3e92, G9_CFL, 2 }, r);
	for (uint8_t r : { 4, 5 }) one_chip({ 0x9bc4, G9_CML, 2 }, r);
}

// SPEC 11: what the manuals list, as far as registers show it while a client's batch runs
void workarounds_in_force() {
	for (int kbl = 0; kbl < 2; kbl++) {
		Config c;
		if (kbl) { c.device = 0x5916; c.revision = 2; }
		Env e(c);
		if (!e.start()) return;
		Cl a(e), b(e);
		a.map(DATA);
		b.map(DATA);
		for (int i = 0; i < 3; i++) CHECK(a.store(DATA, 1) && b.store(DATA, 1) && a.wait() && b.wait());
		e.chip.atBatch.clear();
		CHECK(a.store(DATA, 1) && a.wait());
		auto &r = e.chip.atBatch;
		CHECK(r[0x7004] & 1u << 6);                     // 0556, skl16 p.16
		CHECK((r[0x0d00] & 0xe) == 0xe);                // 0838, skl16 p.38
		CHECK(r[0x7300] & 1u << (kbl ? 4 : 5));         // 0550 kbl16 p.5, 0540 skl16 p.16
		CHECK(r[0x9044] & 1u << 30);                    // F.L23
		if (!kbl) CHECK(!(r[0x9424] & 1));              // F.L23, SKL
		CHECK((r[0xb118] >> 21 & 3) == 1);              // F.L15: bit 21 set, 22 clear; the switch batch (F.L12) sets both only for its flush
		CHECK(e.chip.count("wa-0572") >= 2);            // skl16 p.17: indirect context batch
	}
}

// A client that is closed while another one runs, with the PC's sleep in between: nothing may point to its memory after it is gone
void close_across_sleep() {
	Env e;
	if (!e.start()) return;
	Cl gate(e), a(e);
	Buf g = gate.map(DATA);
	a.map(DATA);
	CHECK(a.store(DATA, 1) && a.wait());
	Cmds w;
	w.waitFor(DATA, 1).end();
	CHECK(gate.run(w));
	e.pump(20);
	e.chip.call();
	CHECK(g9TryClose(e.h, a.c) == G9_EAGAIN);       // the engine is taken
	g.cpu[0] = 1;
	e.chip.call();
	CHECK(g9Sleep(e.h));
	e.chip.powerLoss();
	e.chip.idle(1000);
	CHECK(g9Wake(e.h));
	CHECK(a.close() == G9_OK);
	CHECK(gate.wait() && gate.store(DATA + 4, 5) && gate.wait() && g.cpu[1] == 5);
}

// g9.h: 8 byte aligned, inside 48 bits
void batch_ranges() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	a.map(DATA);
	const uint64_t top = 1ull << 48;
	const G9Batch wrong[] = { { top, 8 }, { top + PAGE, 8 }, { 1ull << 63, 64 }, { ~7ull, 8 }, { top - 8, 16 }, { DATA + 4, 8 }, { DATA, 0 } };
	for (const G9Batch &b : wrong) CHECK(a.submit({ b }) == G9_EINVAL);
	CHECK(a.store(DATA, 1) && a.wait());
}

void random_run() {
	std::mt19937 rnd(20261225);
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	struct R { std::unique_ptr<Cl> c; std::map<uint64_t, uint32_t> want; };
	std::vector<R> cl;
	auto drain = [&](R &r) {
		CHECK(r.c->wait(3000));
		for (auto &w : r.want) CHECK(r.c->pages[w.first].cpu[0] == w.second);
	};
	for (int step = 0; step < 1500 && !bad; step++) {
		uint32_t op = rnd() % 100;
		if (cl.size() < 2 || (op < 6 && cl.size() < 6)) {
			cl.push_back({ std::unique_ptr<Cl>(new Cl(e)), {} });
			if (!cl.back().c->c) return;
			continue;
		}
		size_t k = rnd() % cl.size();
		R &r = cl[k];
		uint64_t va = DATA + (uint64_t)(rnd() % 8) * (rnd() % 2 ? PAGE : 0x40000000ull);
		if (op < 25) {
			if (!r.want.count(va) && !r.c->pages.count(va)) { r.c->map(va); r.want[va] = 0; }
		} else if (op < 65) {
			if (r.want.empty()) continue;
			auto i = std::next(r.want.begin(), rnd() % r.want.size());
			if (r.c->last - r.c->finished() > 12) drain(r);
			uint32_t v = rnd();
			CHECK(r.c->store(i->first, v));
			i->second = v;
		} else if (op < 76) {
			if (!r.want.count(va)) continue;
			drain(r);
			CHECK(r.c->unmap(va) == G9_OK);
			r.want.erase(va);
		} else if (op < 82) {
			if (rnd() % 2) drain(r);
			CHECK(r.c->close() == G9_OK);
			cl.erase(cl.begin() + k);
		} else if (op < 84) {
			e.chip.call();
			CHECK(g9Sleep(e.h));
			e.chip.powerLoss();
			CHECK(g9Wake(e.h));
		} else if (op < 87) {
			drain(r);
			CHECK(r.c->submit({ r.c->loop() }) == G9_OK);
			CHECK(pumpUntilDead(*r.c));
			CHECK(r.c->close() == G9_OK);
			cl.erase(cl.begin() + k);
		} else
			e.pump(rnd() % 100);
		if (bad) printf("  random step %d, op %u\n", step, op);
	}
	for (auto &r : cl) drain(r);
}

// Start and wake on a chip left in odd states: every value of both status pointers
void odd_states_at_start_and_wake() {
	Env e;
	for (uint32_t p = 0; p < 8; p++) {
		e.chip.leaveOdd(p, 7 - p);
		if (!e.start()) return;
		{
			Cl a(e), b(e);
			Buf x = a.map(DATA), y = b.map(DATA);
			auto work = [&](uint32_t base) {
				for (uint32_t i = 1; i <= 8; i++) CHECK(a.store(DATA, base + i) && b.store(DATA, base + i) && a.wait() && b.wait());
				CHECK(x.cpu[0] == base + 8 && y.cpu[0] == base + 8);
			};
			work(100);
			e.chip.call();
			CHECK(g9Sleep(e.h));
			e.chip.powerLoss();
			e.chip.leaveOdd((p + 3) & 7, p);
			e.chip.call();
			CHECK(g9Wake(e.h));
			work(200);
			CHECK(a.close() == G9_OK && b.close() == G9_OK);
		}
		CHECK(e.stop() == G9_OK);
		if (bad) { printf("  write pointer %u\n", p); return; }
	}
}

// What a client can write outside its image (B118h above all) or through a FORCE_TO_NONPRIV slot: the model checks the slots at
// every client batch; here the registers are compared after a normal job, after a hang and after sleep
void nothing_left_after_hang_or_wake() {
	Env e;
	e.chip.leaveOdd(0, 0);
	if (!e.start()) return;
	limit(e, 20);
	const uint32_t regs[] = { 0xb118, 0x2b00, 0x91b8, 0x91bc, 0x91c0, 0x91c4, 0x2600, 0x7034 };
	const int n = sizeof regs / sizeof *regs;
	Cl r(e);
	Buf d = r.map(DATA);
	auto look = [&] {
		Cmds k;
		for (int i = 0; i < n; i++) k.srm(regs[i], DATA + 4 * i);
		k.end();
		CHECK(r.run(k) && r.wait());
		return std::vector<uint32_t>(d.cpu, d.cpu + n);
	};
	std::vector<uint32_t> before = look();
	for (int round = 0; round < 3; round++) {
		Cl w(e);
		w.map(DATA);
		Cmds k;
		for (int i = 0; i < n; i++) k.lri(regs[i], 0x5a5a5a5a);
		if (round == 1) k.start(0);                                 // loops on itself, address patched below
		else k.end();
		if (round == 1) {
			uint64_t va = BATCH + (uint64_t)(w.slot % SLOTS) * PAGE, self = va + (k.d.size() - 3) * 4;
			k.d[k.d.size() - 2] = (uint32_t)self;
			k.d[k.d.size() - 1] = (uint32_t)(self >> 32);
			k.noop();
			CHECK(w.run(k));
			CHECK(pumpUntilDead(w));
		} else
			CHECK(w.run(k) && w.wait());
		CHECK(w.close() == G9_OK);
		if (round == 2) {
			e.chip.call();
			CHECK(g9Sleep(e.h));
			e.chip.powerLoss();
			e.chip.call();
			CHECK(g9Wake(e.h));
		}
		std::vector<uint32_t> after = look();
		for (int i = 0; i < n; i++)
			if (after[i] != before[i]) { CHECK(after[i] == before[i]); printf("  register %x, round %d\n", regs[i], round); }
		CHECK(after == before);
	}
}

// One client after another with nobody in between: the engine may still hold the last one's state (skl02d p.132)
void a_successor_gets_nothing() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	std::vector<uint32_t> first;
	const uint32_t regs[] = { 0x2600, 0x2604, 0x7034, 0x2400, 0x5280, 0x2310 };
	for (int i = 0; i < 6; i++) {
		Cl a(e);
		Buf d = a.map(DATA);
		Cmds k;
		for (int j = 0; j < 6; j++) k.srm(regs[j], DATA + 4 * j);
		for (uint32_t r : regs) k.lri(r, 0x5a5a5a5a);
		k.end();
		CHECK(a.run(k) && a.wait());
		std::vector<uint32_t> got(d.cpu, d.cpu + 6);
		if (first.empty()) first = got;
		CHECK(got == first);
		if (i == 3) { CHECK(a.submit({ a.loop() }) == G9_OK); CHECK(pumpUntilDead(a)); }
		CHECK(a.close() == G9_OK);
	}
}

// Out of memory inside a map that needs new tables: what it had taken is given back at once
void a_failed_map_keeps_nothing() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	a.map(DATA);
	Buf p = e.chip.page();
	std::vector<uint64_t> bus(1500, p.bus);
	const uint64_t va = 0x8000000000ull - 600 * PAGE;      // over a 512 GB line: two new branches
	int failures = 0;
	for (uint64_t k = 0; k < 100; k++) {
		size_t dma = e.chip.liveDma(), heap = e.chip.liveHeap();
		uint64_t failed = e.chip.failed;
		e.chip.failAt = e.chip.allocCalls + k;
		e.chip.call();
		int r = g9Map(e.h, a.c, va, bus.data(), bus.size(), 0);
		e.chip.failAt = UINT64_MAX;
		if (e.chip.failed == failed) { CHECK(r == G9_OK); break; }
		failures++;
		CHECK(r == G9_ENOMEM);
		CHECK(e.chip.liveDma() == dma && e.chip.liveHeap() == heap);
		if (r != G9_ENOMEM) break;
	}
	CHECK(failures > 0);
	CHECK(a.store(va, 7) && a.wait() && p.cpu[0] == 7);
}

// SPEC: an unknown revision counts as the newest known one (H.1, F.L15), so nothing meant for early steppings
void unknown_revisions() {
	const struct { uint16_t id; uint8_t newest, unknown[3]; } f[] = {
		{ 0x1912, 0x0a, { 0x0b, 0x20, 0xff } }, { 0x5916, 7, { 8, 0x20, 0xff } },
		{ 0x3e92, 2, { 3, 0x20, 0xff } }, { 0x9bc4, 5, { 6, 0x20, 0xff } },
	};
	for (auto &x : f) {
		std::map<uint32_t, uint32_t> want;
		for (int i = 0; i < 4; i++) {
			Config c;
			c.device = x.id;
			c.revision = i ? x.unknown[i - 1] : x.newest;
			Env e(c);
			if (!e.start()) return;
			Cl a(e);
			a.map(DATA);
			CHECK(a.store(DATA, 1) && a.wait());
			if (!i) want = e.chip.atBatch;
			CHECK(e.chip.atBatch == want);
			auto &r = e.chip.atBatch;
			if (x.id == 0x1912) CHECK(!(r[0x4ab0] & 1u << 18));                 // SKL until H0, F.L15
			if (x.id == 0x5916) {
				CHECK(!(r[0x4ab8] & 1u << 28));                                  // 0865, kbl16 p.14
				CHECK(!(r[0x9400] & 1u << 22));                                  // 0860, 0864, kbl16 p.13-14
				CHECK(!(r[0x9430] & 1u << 14));                                  // 0574, kbl16 p.7
				CHECK(r[0x83a4] != 0xffff0020);                                  // 0581, kbl16 p.7
			}
			if (bad) { printf("  chip %04x revision %u\n", x.id, c.revision); return; }
		}
	}
}

// Clients that write whatever they can reach, wherever they can reach it, and then hang. Status pages are global memory: by skl06
// p.48 no chosen value of a batch gets there. MI_REPORT_HEAD isn't privileged and writes the ring head (skl02a p.985)
void a_hostile_client_cannot_forge_status() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	Cl good(e);
	Buf gd = good.map(DATA);
	const uint32_t values[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 16, 0x7fffffff, 0x80000000, 0xffffffff };
	for (uint32_t round = 1; round <= 10; round++) {
		Cl a(e);
		a.map(DATA);
		CHECK(a.store(DATA, 1) && a.wait());
		std::vector<uint64_t> reach = e.chip.writable(e.chip.lastClientRoot);
		for (uint32_t v : values) {
			Cmds k;
			for (size_t i = 0; i < reach.size() && i < 8; i++)
				if (reach[i] < BATCH || reach[i] >= BATCH + SLOTS * PAGE)
					for (uint32_t o = 0; o < 0x100; o += 16) k.store(reach[i] + o, v);
			for (uint32_t o = 0x40; o < 0x140; o += 8) {
				k.dw({ 0x10800001, o, v });                                // MI_STORE_DATA_INDEX, per process page
				k.dw({ 0x10a00001, o, v });
				k.pipe(1u << 21 | 1u << 14 | 1u << 20, o, v);              // store data index
				k.pipe(1u << 24 | 1u << 21 | 1u << 14 | 1u << 20, o, v);
			}
			k.dw({ 0x03800000 }).lri(0x2600, v).lri(0xb118, v).noop();      // MI_REPORT_HEAD
			k.end();
			if (k.d.size() * 4 > PAGE) { k.d.resize(PAGE / 4 - 2); k.d.push_back(0x05000000); k.d.push_back(0); }
			CHECK(a.run(k));
		}
		CHECK(a.wait());
		CHECK(a.submit({ a.loop() }) == G9_OK);
		uint64_t stuckAt = a.last;
		CHECK(good.store(DATA, round));
		CHECK(pumpUntilDead(a));
		CHECK(a.finished() < stuckAt);
		CHECK(good.wait() && gd.cpu[0] == round);
		CHECK(!g9Dead(good.c) && !g9Lost(e.h));
		CHECK(a.close() == G9_OK);
		if (bad) { printf("  round %u\n", round); return; }
	}
}

// SPEC D10, skl06 p.49-50: 7004h, 7008h and 7034h are open to any batch, 7014h by slot 0 alone, and all four are saved with the
// context. Everything else of a context's workaround registers is privileged: the write is dropped
void own_registers_are_a_clients_own() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	const struct { uint32_t reg, bit; } own[] = { { 0x7014, 8 }, { 0x7004, 12 }, { 0x7008, 15 }, { 0x7034, 32 } };
	const uint32_t closed[] = { 0x20d4, 0x20d8, 0x20e0, 0x20e4, 0x2248, 0x2580, 0x7300, 0x7304, 0xe100, 0xe180, 0xe184, 0xe188, 0xe194,
	                            0xe4f0 };
	auto look = [&](Cl &c) {
		Cmds k;
		uint32_t at = 0;
		for (auto &r : own) k.srm(r.reg, DATA + 4 * at++);
		for (uint32_t r : closed) k.srm(r, DATA + 4 * at++);
		k.end();
		CHECK(c.run(k) && c.wait());
		return std::vector<uint32_t>(c.pages[DATA].cpu, c.pages[DATA].cpu + at);
	};
	Cl a(e), b(e);
	a.map(DATA);
	b.map(DATA);
	std::vector<uint32_t> def = look(b), mine = look(a);
	CHECK(mine == def);
	Cmds w;
	for (size_t i = 0; i < 4; i++) {
		uint32_t bit = own[i].bit;
		mine[i] = bit == 32 ? 0x80000040u : def[i] ^ 1u << bit;
		w.lri(own[i].reg, bit == 32 ? mine[i] : 1u << (16 + bit) | (mine[i] & 1u << bit));
	}
	for (size_t i = 0; i < sizeof closed / sizeof *closed; i++) w.lri(closed[i], 0xffff0000u | (~def[4 + i] & 0xffff));
	w.end();
	uint64_t dropped = e.chip.count("dropped-privileged");
	CHECK(a.run(w) && a.wait());
	CHECK(e.chip.count("dropped-privileged") == dropped + sizeof closed / sizeof *closed);
	auto same = [&](const std::vector<uint32_t> &got, const std::vector<uint32_t> &want, const char *who) {
		for (size_t i = 0; i < got.size(); i++)
			if (got[i] != want[i]) {
				CHECK(got[i] == want[i]);
				printf("  %s, register %x\n", who, i < 4 ? own[i].reg : closed[i - 4]);
				return;
			}
		CHECK(got == want);
	};
	same(look(a), mine, "the writer");
	same(look(b), def, "another client");
	{
		Cl c(e);
		c.map(DATA);
		same(look(c), def, "a new client");
		CHECK(c.submit({ c.loop() }) == G9_OK);
		CHECK(pumpUntilDead(c));
		CHECK(c.close() == G9_OK);
	}
	same(look(a), mine, "the writer after a hang");
	same(look(b), def, "another client after a hang");
	e.chip.call();
	CHECK(g9Sleep(e.h));
	e.chip.powerLoss();
	e.chip.call();
	CHECK(g9Wake(e.h));
	same(look(a), mine, "the writer after sleep");
	same(look(b), def, "another client after sleep");
}

// SPEC D11: what g9GetInfo says of the chip is what its fuses say (skl02c-mz p.423-428)
void info_follows_the_fuses() {
	struct F { uint8_t slices, ssOff; uint32_t eu[3]; };
	const F fuses[] = {
		{ 1, 8, { 0, 0, 0 } }, { 1, 8, { 0x00800000, 0, 0 } }, { 1, 0xc, { 0x0000c0c0, 0, 0 } }, { 1, 9, { 0, 0, 0 } },
		{ 1, 0xa, { 0x00010000, 0, 0 } }, { 3, 8, { 0x00010300, 0x00800001, 0 } }, { 7, 8, { 0, 0, 0 } }, { 7, 8, { 0x10, 0x00020100, 0x00818181 } },
		{ 2, 8, { 0xffffffff, 0x00000004, 0 } }, { 5, 0xc, { 0x0101, 0, 0x8080 } },
	};
	for (auto &f : fuses) {
		Config c = kindConfig();
		c.slices = f.slices;
		c.subslicesOff = f.ssOff;
		for (int i = 0; i < 3; i++) c.euFuse[i] = f.eu[i];
		Env e(c);
		if (!e.start()) return;
		uint32_t slices = e.chip.fuse(0x9120) >> 25 & 7, subs = ~(e.chip.fuse(0x9120) >> 20) & 0xf, eus = 0;
		for (int s = 0; s < 3; s++)
			for (int n = 0; n < 4; n++)
				if ((slices >> s & 1) && (subs >> n & 1)) eus += 8 - __builtin_popcount(e.chip.fuse(0x9134 + 4 * s) >> 8 * n & 0xff);
		G9Info i{};
		e.chip.call();
		g9GetInfo(e.h, &i);
		CHECK(i.sliceMask == slices);
		CHECK(i.subsliceMask == subs);
		CHECK(i.eus == eus);
		if (bad) { printf("  slices %x, subslices off %x: said %x %x %u, expected %x %x %u\n", f.slices, f.ssOff, i.sliceMask, i.subsliceMask,
		                  i.eus, slices, subs, eus); return; }
	}
}

// the timestamp: all 36 bits, moving at the rate the chip's clock registers give (FACTS L17); 0 while asleep or lost
void info_timestamp_moves() {
	const struct { uint32_t ctc, divide; uint64_t hz; } clocks[] = {
		{ 0x4, 0, 12000000 }, { 0x6, 0, 24000000 }, { 0x2, 0, 6000000 }, { 0x0, 0, 3000000 }, { 0x1, 11 | 1 << 12, 12500000 },
		{ 0x1, 23, 25000000 }, { 0xffffffff, 0, 0 }, { 0x1, 0xffffffff, 0 },        // nonsense: the frequency is not known
	};
	for (auto &k : clocks) {
		Config c = kindConfig();
		c.ctcMode = k.ctc;
		c.tsDivide = k.divide;
		Env e(c);
		e.chip.timestampBase = 0xffffffffull - 1000;            // the low dword wraps during the test
		if (!e.start()) return;
		auto ask = [&] {
			G9Info i{};
			e.chip.call();
			g9GetInfo(e.h, &i);
			return i;
		};
		auto moves = [&] {
			uint64_t at = e.chip.time();
			G9Info a = ask();
			e.chip.idle(10000);
			G9Info b = ask();
			uint64_t ns = e.chip.time() - at, d = b.timestamp - a.timestamp;
			CHECK(a.timestamp != 0 && b.timestamp > a.timestamp && b.timestamp < 1ull << 36);
			uint64_t rate = k.hz ? k.hz : 12000000;          // the counter runs on where nothing can be said of it
			CHECK(d >= 10000 * (rate / 1000000) && d <= ns * (rate / 1000) / 1000000 + 10);
			CHECK(a.timestampHz == k.hz && b.timestampHz == k.hz);
		};
		moves();
		CHECK(ask().timestamp >> 32 == 1);
		e.chip.call();
		CHECK(g9Sleep(e.h));
		CHECK(ask().timestamp == 0);
		e.chip.powerLoss();
		e.chip.call();
		CHECK(g9Wake(e.h));
		moves();
		if (&k == clocks) {                                     // once: a lost chip
			e.lost = true;
			limit(e, 20);
			Cl a(e);
			a.map(DATA);
			e.chip.neverReady = true;
			CHECK(a.submit({ a.loop() }) == G9_OK);
			for (int i = 0; i < 5000 && !g9Lost(e.h); i++) e.pump(1000);
			CHECK(g9Lost(e.h));
			CHECK(ask().timestamp == 0);
		}
		if (bad) { printf("  clock %x %x: the core says %llu Hz\n", k.ctc, k.divide, (unsigned long long)ask().timestampHz); return; }
	}
}

// SPEC D14. The model checks both tables at every client batch; here: a client can't write them, every context reads the same, the
// first one after a hang and after a wake too, and with keepCacheTables they stay as a reset left them
void cache_tables() {
	for (int keep = 0; keep < 2; keep++) {
		Config c = kindConfig();
		c.keepCacheTables = keep;
		Env e(c);
		if (!e.start()) return;
		limit(e, 20);
		auto at = [](uint32_t i) { return i < 64 ? 0xc800 + 4 * i : 0xb020 + 4 * (i - 64); };
		auto look = [&](Cl &a) {
			Cmds k;
			for (uint32_t i = 0; i < 96; i++) k.srm(at(i), DATA + 4 * i);
			k.end();
			CHECK(a.run(k) && a.wait());
			return std::vector<uint32_t>(a.pages[DATA].cpu, a.pages[DATA].cpu + 96);
		};
		auto fresh = [&] {
			Cl n(e);
			n.map(DATA);
			std::vector<uint32_t> v = look(n);
			CHECK(n.close() == G9_OK);
			return v;
		};
		Cl a(e);
		a.map(DATA);
		std::vector<uint32_t> want = look(a);
		if (keep)
			for (uint32_t n = 0; n < 64; n++) CHECK(want[n] == e.chip.llcDefault(n));
		Cmds w;
		for (uint32_t i = 0; i < 96; i++) w.lri(at(i), 0x5a5a5a5a);
		w.end();
		uint64_t dropped = e.chip.count("dropped-privileged");
		CHECK(a.run(w) && a.wait());
		CHECK(e.chip.count("dropped-privileged") == dropped + 96);
		CHECK(look(a) == want);
		CHECK(fresh() == want);
		{
			Cl h(e);
			h.map(DATA);
			CHECK(h.submit({ h.loop() }) == G9_OK);
			CHECK(pumpUntilDead(h));
			CHECK(h.close() == G9_OK);
		}
		CHECK(fresh() == want);
		CHECK(look(a) == want);
		e.chip.call();
		CHECK(g9Sleep(e.h));
		e.chip.powerLoss();
		e.chip.call();
		CHECK(g9Wake(e.h));
		CHECK(fresh() == want);
		CHECK(look(a) == want);
		if (bad) { printf("  keepCacheTables %d\n", keep); return; }
	}
}

// ---- SPEC D16, D17 (F.L19-L21). The default chip: 350 to 1150 MHz, efficient 450: steps 21, 27, 69
constexpr uint32_t LOW = 21, EFF = 27, HIGH = 69;

void rest(Env &e, uint64_t ms) {                        // the core pumped, nothing sent
	uint64_t end = e.chip.time() + ms * 1000000, step = ms > 2000 ? 20000 : ms > 20 ? 1000 : 100;
	while (e.chip.time() < end) e.pump((uint32_t)step);
}
G9Clock clockOf(Env &e) {
	G9Clock c{};
	e.chip.call();
	g9GetClock(e.h, &c);
	return c;
}
void policy(Env &e, uint32_t p) { e.chip.call(); g9SetClock(e.h, p); }

void clock_follows_the_work() {
	Env e;
	if (!e.start()) return;
	G9Clock c = clockOf(e);
	CHECK(c.lowMHz == 350 && c.efficientMHz == 450 && c.highMHz == 1150);
	Cl a(e);
	a.map(DATA);
	rest(e, 40);
	// times after the last job, mains then battery then the caller's own
	auto times = [&](uint64_t t1, uint64_t t2) {
		CHECK(a.store(DATA, 1));
		CHECK(a.wait(2000));
		CHECK(e.chip.askedAtBatch == HIGH);             // there before the job ran
		rest(e, t1 / 2);
		CHECK(e.chip.requested() == HIGH);
		CHECK(a.store(DATA, 2) && a.wait(2000) && e.chip.askedAtBatch == HIGH);
		rest(e, t1 * 8 / 10);                            // T1 counts from the last job
		CHECK(e.chip.requested() == HIGH);
		rest(e, t1 * 4 / 10 + 1);
		CHECK(e.chip.requested() == EFF && clockOf(e).askedMHz == 450);
		rest(e, (t2 - t1) / 2);
		CHECK(e.chip.requested() == EFF);
		rest(e, t2);
		CHECK(e.chip.requested() == LOW);
		c = clockOf(e);
		CHECK(c.askedMHz == 350 && c.runningMHz == 350);
	};
	times(1000, 5000);
	e.chip.call();
	g9SetBattery(e.h, true);
	times(100, 1000);
	e.chip.call();
	g9SetBattery(e.h, false);
	e.chip.call();
	g9SetClockTimes(e.h, false, 10000000, 40000000);
	times(10, 40);
	e.chip.call();
	g9SetClockTimes(e.h, true, 20000000, 60000000);
	g9SetBattery(e.h, true);
	times(20, 60);
	CHECK(e.chip.askedAtBatch == HIGH);
}

void clock_stays_while_jobs_wait() {
	Env e;
	if (!e.start()) return;
	limit(e, 200000);
	Cl a(e);
	Buf d = a.map(DATA);
	Cmds k;
	k.waitFor(DATA, 1).end();
	CHECK(a.run(k) && a.store(DATA + 4, 1));
	rest(e, 45000);                                     // longer than T2, work still there
	CHECK(e.chip.requested() == HIGH && clockOf(e).runningMHz == 1150);
	d.cpu[0] = 1;
	CHECK(a.wait());
}

void clock_policies() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	a.map(DATA);
	const uint32_t want[][2] = { { G9_CLOCK_LOW, LOW }, { G9_CLOCK_HIGH, HIGH }, { G9_CLOCK_EFFICIENT, EFF } };
	for (auto &w : want) {
		policy(e, w[0]);
		CHECK(a.store(DATA, 1) && a.wait() && e.chip.askedAtBatch == w[1]);
		rest(e, 40000);
		CHECK(e.chip.requested() == w[1]);
	}
	policy(e, 99);                                      // ignored
	CHECK(a.store(DATA, 1) && a.wait() && e.chip.askedAtBatch == EFF);
	policy(e, G9_CLOCK_LEAVE);
	uint64_t writes = e.chip.clockWrites;
	CHECK(a.store(DATA, 1) && a.wait() && e.chip.askedAtBatch == EFF);
	rest(e, 40000);
	CHECK(e.chip.clockWrites == writes);
	policy(e, G9_CLOCK_WORK);
	CHECK(a.store(DATA, 1) && a.wait() && e.chip.askedAtBatch == HIGH);
	Config c = kindConfig();
	c.clock = G9_CLOCK_LEAVE;
	Env f(c);
	if (!f.start()) return;
	Cl b(f);
	b.map(DATA);
	CHECK(b.store(DATA, 1) && b.wait());
	rest(f, 100);
	CHECK(f.stop() == G9_OK);
	CHECK(f.chip.clockWrites == 0);
}

// the same job takes longer at the lowest clock
void jobs_take_time_by_the_clock() {
	Env e;
	if (!e.start()) return;
	Cl a(e);
	a.map(DATA);
	Cmds k;
	for (int i = 0; i < 200; i++) k.store(DATA, i);      // one page of commands at most
	k.end();
	G9Batch b = a.make(k);
	uint64_t took[2];
	for (int i = 0; i < 2; i++) {
		policy(e, i ? G9_CLOCK_HIGH : G9_CLOCK_LOW);
		rest(e, 5);
		uint64_t at = e.chip.time();
		CHECK(a.submit(std::vector<G9Batch>(16, b)) == G9_OK);
		while (a.finished() < a.last && e.chip.time() < at + 1000000000) e.pump(5);
		took[i] = e.chip.time() - at;
		CHECK(a.finished() == a.last);
	}
	CHECK(took[0] > took[1] * 3 / 2);
}

void clock_at_sleep_wake_stop_and_after_a_hang() {
	Env e;
	if (!e.start()) return;
	limit(e, 20);
	Cl a(e);
	a.map(DATA);
	for (int round = 0; round < 3; round++) {
		CHECK(a.store(DATA, 1) && a.wait() && e.chip.askedAtBatch == HIGH);
		e.chip.call();
		CHECK(g9Sleep(e.h));
		CHECK(e.chip.requested() == LOW);
		e.chip.powerLoss();
		e.chip.call();
		CHECK(g9Wake(e.h));
		CHECK(e.chip.requested() >= LOW);               // set up again
		CHECK(a.store(DATA, 2) && a.wait() && e.chip.askedAtBatch == HIGH);
		rest(e, 5);
		CHECK(clockOf(e).runningMHz == 1150);
		Cl h(e);
		h.map(DATA);
		CHECK(h.submit({ h.loop() }) == G9_OK);
		CHECK(a.store(DATA, 3));
		CHECK(pumpUntilDead(h) && a.wait() && e.chip.askedAtBatch == HIGH);
		CHECK(h.close() == G9_OK);
	}
	CHECK(e.stop() == G9_OK);
	CHECK(e.chip.requested() == LOW);
}

void clock_of_a_lost_chip_is_left_alone() {
	Env e;
	if (!e.start()) return;
	e.lost = true;
	limit(e, 20);
	Cl a(e);
	a.map(DATA);
	e.chip.neverReady = true;
	CHECK(a.submit({ a.loop() }) == G9_OK);
	for (int i = 0; i < 5000 && !g9Lost(e.h); i++) e.pump(1000);
	CHECK(g9Lost(e.h));
	uint64_t writes = e.chip.clockWrites;
	policy(e, G9_CLOCK_HIGH);
	policy(e, G9_CLOCK_LOW);
	e.chip.call();
	g9SetBattery(e.h, true);
	rest(e, 40000);
	clockOf(e);
	e.stop();
	CHECK(e.chip.clockWrites == writes);
}

void clock_limits_the_part_reports() {
	const uint32_t caps[] = { 0, 0xffffffff, 0x00170907, 0x000a0a0a, 0x00060c12, 0x00071022, 0x00070907 + 1 };
	for (uint32_t cap : caps) {
		Config c = kindConfig();
		c.rpCaps = cap;
		Env e(c);
		if (!e.start()) return;                          // the model complains of any request outside them
		Cl a(e);
		a.map(DATA);
		CHECK(a.store(DATA, 1) && a.wait());
		for (uint32_t p : { G9_CLOCK_HIGH, G9_CLOCK_LOW, G9_CLOCK_EFFICIENT, G9_CLOCK_WORK }) {
			policy(e, p);
			CHECK(a.store(DATA, 1) && a.wait());
		}
		G9Clock k = clockOf(e);
		if (!e.chip.limitsMakeSense()) CHECK(k.askedMHz == 0 && e.chip.requested() == 0);
		else {
			CHECK(k.lowMHz == (cap >> 16 & 0xff) * 50 && k.highMHz == (cap & 0xff) * 50);
			CHECK(k.efficientMHz >= k.lowMHz && k.efficientMHz <= k.highMHz);
			CHECK(e.chip.askedAtBatch == e.chip.highStep());
		}
		if (bad) { printf("  limits %08x\n", cap); return; }
	}
}

// SPEC D17: only when asked for; every wait bounded; given up for good
void ring_clock_and_the_mailbox() {
	for (int kind = -1; kind < 4; kind++) {
		Config c = kindConfig();
		c.ringClock = kind >= 0;
		c.mailbox = kind > 0 ? kind : 0;
		Env e(c);
		uint64_t at = e.chip.time();
		if (!e.start()) return;
		CHECK(e.chip.time() - at < 300000000);
		Cl a(e);
		a.map(DATA);
		CHECK(a.store(DATA, 1) && a.wait() && e.chip.askedAtBatch == HIGH);
		auto table = [&] { return e.chip.ringSet.size() == (HIGH - LOW) / 3 + 1; };
		// F.L20: the mailbox's efficient value (500) is better than the first guess (450); keeping the guess is allowed
		if (kind == 0) CHECK(table() && (clockOf(e).efficientMHz == 500 || clockOf(e).efficientMHz == 450));
		else CHECK(e.chip.ringSet.empty() && clockOf(e).efficientMHz == 450);
		for (int round = 0; round < 2; round++) {
			rest(e, 100);
			e.chip.call();
			CHECK(g9Sleep(e.h));
			e.chip.powerLoss();
			at = e.chip.time();
			e.chip.call();
			CHECK(g9Wake(e.h));
			CHECK(e.chip.time() - at < 300000000);
			CHECK(a.store(DATA, 2) && a.wait() && e.chip.askedAtBatch == HIGH);
			if (kind == 0) CHECK(table());
		}
		if (kind < 0) CHECK(e.chip.mailboxTouches == 0);
		if (bad) { printf("  mailbox %d\n", kind); return; }
	}
}

// ---- SPEC D19, D20: the completion interrupt (H.18). Each runs on both readings of the two things the manuals leave open, and from
// firmware leftovers
struct Way { bool series, resetClears, leftovers; };
const Way ways[] = { { true, true, false }, { true, false, false }, { false, true, false }, { false, false, false }, { true, true, true },
                     { false, false, true } };

Config irqConfig() {
	Config c = kindConfig();
	c.interrupts = true;
	return c;
}
void setWay(Env &e, const Way &w) {
	e.chip.irqSeries = w.series;
	e.chip.irqResetClears = w.resetClears;
	if (w.leftovers) e.chip.leaveInterrupts();
}
// nothing left that could raise the render engine's interrupt (the blitter's bits are not ours)
bool disarmed(const Env &e) { return !(e.chip.irqIer & 0xffff); }

// pumps only when the handler asks for it. No timer
bool byInterruptAlone(Env &e, std::vector<std::unique_ptr<Cl>> &cl, uint32_t ms = 200) {
	uint64_t end = e.chip.time() + ms * 1000000ull;
	for (;;) {
		bool all = true;
		for (auto &c : cl) all &= c->finished() == c->last;
		if (all) return true;
		if (e.chip.time() > end) return false;
		if (e.wake) {
			e.wake = false;
			e.chip.call();
			g9Pump(e.h);
		} else
			e.chip.idle(20);
	}
}
// a timer beside the interrupt, as the kext has it
bool byBoth(Env &e, std::vector<std::unique_ptr<Cl>> &cl, uint32_t ms = 2000) {
	uint64_t end = e.chip.time() + ms * 1000000ull;
	for (;;) {
		bool all = true;
		for (auto &c : cl) all &= c->finished() == c->last;
		if (all) return true;
		if (e.chip.time() > end) return false;
		for (int i = 0; i < 10 && !e.wake; i++) e.chip.idle(20);
		e.wake = false;
		e.chip.call();
		g9Pump(e.h);
	}
}
std::vector<std::unique_ptr<Cl>> clients(Env &e, int n) {
	std::vector<std::unique_ptr<Cl>> v;
	for (int i = 0; i < n; i++) {
		v.emplace_back(new Cl(e));
		v.back()->map(DATA);
	}
	return v;
}
void jobs(std::vector<std::unique_ptr<Cl>> &cl, int n, uint32_t base) {
	for (int j = 0; j < n; j++)
		for (auto &c : cl) CHECK(c->store(DATA + 4 * (j % 64), base + j));
}
void stored(std::vector<std::unique_ptr<Cl>> &cl, int n, uint32_t base) {
	for (auto &c : cl) CHECK(c->pages[DATA].cpu[(n - 1) % 64] == base + n - 1);
}

void irq_alone_finishes_jobs() {
	for (auto &w : ways) {
		Env e(irqConfig());
		setWay(e, w);
		if (!e.start()) return;
		limit(e, 20);
		CHECK(!g9Interrupt(e.h) || w.leftovers);        // nothing of ours is pending
		auto cl = clients(e, 3);
		jobs(cl, 30, 100);
		CHECK(byInterruptAlone(e, cl));
		stored(cl, 30, 100);
		// one at a time, from an idle engine
		for (int i = 0; i < 5; i++) {
			CHECK(cl[0]->store(DATA, i));
			CHECK(byInterruptAlone(e, cl));
		}
		// after the reset of a hung engine
		{
			Cl h(e);
			h.map(DATA);
			CHECK(h.submit({ h.loop() }) == G9_OK);
			CHECK(pumpUntilDead(h));
			CHECK(h.close() == G9_OK);
		}
		jobs(cl, 10, 200);
		CHECK(byInterruptAlone(e, cl));
		stored(cl, 10, 200);
		// after sleep
		CHECK(e.sleep());
		CHECK(disarmed(e) || w.leftovers);
		uint64_t edges = e.chip.edges;
		e.chip.powerLoss();
		e.wake = false;
		e.chip.idle(1000);
		CHECK(e.chip.edges == edges);
		e.chip.call();
		CHECK(g9Wake(e.h));
		e.chip.setMaster(true);
		jobs(cl, 10, 300);
		CHECK(byInterruptAlone(e, cl));
		stored(cl, 10, 300);
		for (int i = 0; i < 100; i++) e.pump();                 // a late status entry is still its own
		uint64_t before = e.chip.edges;
		rest(e, 50);
		CHECK(e.chip.edges == before);                  // no interrupt without work
		e.chip.call();
		CHECK(!g9Interrupt(e.h));
		G9Stats s{};
		g9GetStats(e.h, &s);
		CHECK(s.interrupts >= e.ours && e.ours > 20);
		if (bad) { printf("  series %d, reset clears %d, leftovers %d\n", w.series, w.resetClears, w.leftovers); return; }
	}
}

// A job whose context goes on raises one event, the notify: no context switch behind it to make up for one mishandled. A client
// alone may have several jobs in one turn (SPEC D1), so they are queued while another client holds the engine
void irq_one_event_per_job() {
	for (auto &w : ways) {
		Env e(irqConfig());
		setWay(e, w);
		if (!e.start()) return;
		Cl a(e), gate(e);
		Buf d = a.map(DATA), g = gate.map(DATA);
		// pumps only when asked, until `done`; false: nobody asked
		auto until = [&](uint64_t done) {
			for (int i = 0; i < 300 && a.finished() < done; i++) {
				if (e.wake) {
					e.wake = false;
					e.chip.call();
					g9Pump(e.h);
				} else
					e.chip.idle(20);
			}
			return a.finished() == done;
		};
		for (int round = 0; round < 3; round++) {
			d.cpu[0] = d.cpu[1] = d.cpu[2] = g.cpu[0] = 0;
			Cmds hold, job[3];
			hold.waitFor(DATA, 1).end();
			CHECK(gate.run(hold));
			for (int i = 0; i < 3; i++) {
				job[i].waitFor(DATA + 4 * i, 1).end();
				CHECK(a.run(job[i]));
			}
			g.cpu[0] = 1;
			CHECK(gate.wait());
			for (int i = 0; i < 100; i++) e.pump();          // the engine has a's turn, and what that raised is taken
			e.wake = false;
			for (int i = 0; i < 3; i++) {
				d.cpu[i] = 1;
				CHECK(until(a.last - 2 + i));
			}
			if (bad) { printf("  series %d, reset clears %d, round %d\n", w.series, w.resetClears, round); return; }
		}
	}
}

// completions that fall between the handler's read and its clear
void irq_event_during_ack() {
	for (auto &w : ways) {
		Env e(irqConfig());
		setWay(e, w);
		if (!e.start()) return;
		auto cl = clients(e, 4);
		e.chip.slowAck = true;
		for (int round = 0; round < 10; round++) {
			jobs(cl, 1 + round % 4, 10 * round);
			CHECK(byInterruptAlone(e, cl, 500));
		}
		e.chip.slowAck = false;
		if (bad) { printf("  series %d\n", w.series); return; }
	}
}

// The message is late and the pump's own accesses to the registers take long: the pump may take an event from the handler, but then it
// must have seen what the event was for
void irq_late_delivery_beside_the_pump() {
	for (auto &w : ways) {
		for (uint64_t late : { 0ull, 30000ull, 700000ull }) {
			Env e(irqConfig());
			setWay(e, w);
			if (!e.start()) return;
			auto cl = clients(e, 3);
			e.chip.lateNs = late;
			e.chip.slowIrqRegs = true;
			for (int round = 0; round < 8; round++) {
				jobs(cl, 1 + round % 3, 10 * round);
				CHECK(byInterruptAlone(e, cl, 500));
			}
			e.chip.slowIrqRegs = false;
			e.chip.lateNs = 0;
			if (bad) { printf("  series %d, late %llu ns\n", w.series, (unsigned long long)late); return; }
		}
	}
}

// interrupts that don't arrive, don't clear or don't stop: time may be lost, never a job; a storm ends them
void irq_missing_stuck_and_storm() {
	const char *what[] = { "lost", "stuck notify bit", "stuck switch bit", "storm", "a display event holds the line up" };
	for (int kind = 0; kind < 5; kind++) {
		Env e(irqConfig());
		if (!e.start()) return;
		auto cl = clients(e, 2);
		if (kind == 0) e.chip.loseEdges = true;
		if (kind == 1) e.chip.stuckIir = 1 << 4;
		if (kind == 2) e.chip.stuckIir = 1 << 8;
		if (kind == 3) e.chip.storm = true;
		if (kind == 4) { e.chip.deIer = 1; e.chip.displayEvent(); }
		for (int round = 0; round < 20; round++) {
			jobs(cl, 5, 10 * round);
			CHECK(byBoth(e, cl));
			stored(cl, 5, 10 * round);
		}
		if (kind >= 1 && kind <= 3) {
			for (int i = 0; i < 200; i++) e.pump(500);
			uint64_t handled = e.chip.handled;
			for (int i = 0; i < 100; i++) e.pump(500);
			CHECK(e.chip.handled == handled);           // switched off
			CHECK(handled < 5000);
			CHECK(disarmed(e));
		}
		if (kind == 4) CHECK(e.chip.deIer == 1 && e.chip.deIir == 1);
		jobs(cl, 5, 900);
		CHECK(byBoth(e, cl));
		if (bad) { printf("  %s: %llu handler runs\n", what[kind], (unsigned long long)e.chip.handled); return; }
	}
}

void irq_hostile_notify_and_hang() {
	for (auto &w : ways) {
		Env e(irqConfig());
		setWay(e, w);
		if (!e.start()) return;
		limit(e, 20);
		auto cl = clients(e, 1);
		Cl a(e);
		a.map(DATA);
		uint64_t va = BATCH + (uint64_t)(a.slot % SLOTS) * PAGE;
		Cmds k;
		k.pipe(1u << 20 | 1u << 8).start(va).dw({ 0 });         // notify, and round again
		CHECK(a.run(k));
		jobs(cl, 3, 50);
		uint64_t end = e.chip.time() + 1000000000ull;
		while (!g9Dead(a.c) && e.chip.time() < end) e.pump(100);
		CHECK(g9Dead(a.c));
		CHECK(byBoth(e, cl));
		stored(cl, 3, 50);
		CHECK(a.close() == G9_OK);
		uint64_t handled = e.chip.handled;
		jobs(cl, 3, 60);
		CHECK(byBoth(e, cl));
		if (e.chip.handled == handled) e.chip.counts["irq-off-after-hostile"]++;       // switched off for good is allowed
		if (bad) { printf("  series %d\n", w.series); return; }
	}
}

// across sleep, stop and g9InterruptOff nothing stays armed, also with one pending
void irq_off_across_sleep_and_stop() {
	for (auto &w : ways) {
		if (w.leftovers) continue;
		Env e(irqConfig());
		setWay(e, w);
		if (!e.start()) return;
		auto cl = clients(e, 1);
		e.chip.loseEdges = true;                        // what arrives stays pending
		jobs(cl, 3, 1);
		CHECK(byBoth(e, cl));
		CHECK(e.sleep());
		CHECK(disarmed(e));
		uint64_t edges = e.chip.edges;
		rest(e, 5);
		CHECK(e.chip.edges == edges);
		e.chip.powerLoss();
		e.chip.call();
		CHECK(g9Wake(e.h));
		e.chip.setMaster(true);
		jobs(cl, 3, 2);
		CHECK(byBoth(e, cl));
		CHECK(e.stop() == G9_OK);
		CHECK(disarmed(e));
		e.chip.setMaster(true);
		edges = e.chip.edges;
		e.chip.idle(1000);
		CHECK(e.chip.edges == edges);
		if (bad) { printf("  series %d, reset clears %d\n", w.series, w.resetClears); return; }
	}
	// off for good
	Env e(irqConfig());
	if (!e.start()) return;
	limit(e, 20);
	auto cl = clients(e, 1);
	e.chip.call();
	g9InterruptOff(e.h);
	CHECK(disarmed(e));
	uint64_t edges = e.chip.edges;
	jobs(cl, 3, 1);
	CHECK(byBoth(e, cl));
	{
		Cl h(e);
		h.map(DATA);
		CHECK(h.submit({ h.loop() }) == G9_OK);
		CHECK(pumpUntilDead(h));
	}
	CHECK(e.sleep());
	e.chip.powerLoss();
	e.chip.call();
	CHECK(g9Wake(e.h));
	e.chip.setMaster(true);
	jobs(cl, 3, 2);
	CHECK(byBoth(e, cl));
	CHECK(disarmed(e) && e.chip.edges == edges);
}

// with the field off none of it is touched (the model complains), and the calls say and do nothing
void irq_off_touches_nothing() {
	Config c = kindConfig();
	c.interrupts = false;
	Env e(c);
	if (!e.start()) return;
	limit(e, 20);
	auto cl = clients(e, 1);
	jobs(cl, 3, 1);
	CHECK(byBoth(e, cl));
	e.chip.call();
	CHECK(!g9Interrupt(e.h));
	g9InterruptOff(e.h);
	{
		Cl h(e);
		h.map(DATA);
		CHECK(h.submit({ h.loop() }) == G9_OK);
		CHECK(pumpUntilDead(h));
	}
	CHECK(e.sleep());
	e.chip.powerLoss();
	e.chip.call();
	CHECK(g9Wake(e.h));
	jobs(cl, 3, 2);
	CHECK(byBoth(e, cl));
	CHECK(e.chip.irqImr == Chip::IMR_OFF && e.chip.irqIer == Chip::IER_OTHER && e.chip.edges == 0);
}

// what it saves: pumps and the time until a job is seen finished, against a pump every 200 us
void irq_pumps_per_job() {
	double pumps[2], us[2];
	for (int irq = 0; irq < 2; irq++) {
		Config c = kindConfig();
		c.interrupts = irq;
		Env e(c);
		if (!e.start()) return;
		Cl a(e);
		a.map(DATA);
		Cmds k;
		for (int i = 0; i < 100; i++) k.store(DATA, i);
		k.end();
		G9Batch b = a.make(k);
		uint64_t n = 0, total = 0;
		for (int j = 0; j < 50; j++) {
			uint64_t at = e.chip.time();
			e.wake = false;
			CHECK(a.submit({ b }) == G9_OK);
			while (a.finished() < a.last && e.chip.time() < at + 100000000) {
				if (irq)
					while (!e.wake && e.chip.time() < at + 100000000) e.chip.idle(5);
				else
					e.chip.idle(200);
				e.wake = false;
				e.chip.call();
				g9Pump(e.h);
				n++;
			}
			total += e.chip.time() - at;
			CHECK(a.finished() == a.last);
		}
		pumps[irq] = n / 50.0;
		us[irq] = total / 50000.0;
	}
	printf("note  pumps per job: %.2f polled every 200 us, %.2f by interrupt; seen finished after %.0f us and %.0f us\n", pumps[0], pumps[1],
	       us[0], us[1]);
	CHECK(us[1] < us[0]);
}

#define T(f) { #f, f }
const struct { const char *name; void (*fn)(); } tests[] = {
	T(probe_table), T(unknown_chip_untouched), T(start_stop_nothing_left), T(one_job), T(room_514_batches), T(ring_wraps),
	T(clients_127_take_turns), T(a_flood_does_not_starve), T(isolation_between_clients), T(isolation_from_global_space_and_privilege),
	T(read_only_and_uncached), T(map_errors), T(out_of_memory_everywhere), T(unmap_while_jobs_run),
	T(unmap_with_an_idle_engine_and_others_running), T(nothing_leaks_in_registers), T(a_hang_among_innocents), T(long_jobs_under_the_limit),
	T(hang_while_closing_and_leaving), T(stop_with_work_under_way), T(a_chip_that_is_not_there), T(never_ready_for_reset),
	T(reset_never_completes), T(chip_vanishes), T(sleep_and_wake), T(status_buffer_wraps), T(every_chip_and_stepping),
	T(workarounds_in_force), T(random_run), T(close_across_sleep), T(batch_ranges), T(odd_states_at_start_and_wake), T(nothing_left_after_hang_or_wake),
	T(a_successor_gets_nothing), T(a_failed_map_keeps_nothing), T(unknown_revisions), T(a_hostile_client_cannot_forge_status),
	T(own_registers_are_a_clients_own), T(info_follows_the_fuses), T(info_timestamp_moves), T(cache_tables),
	T(clock_follows_the_work), T(clock_stays_while_jobs_wait), T(clock_policies), T(jobs_take_time_by_the_clock),
	T(clock_at_sleep_wake_stop_and_after_a_hang), T(clock_of_a_lost_chip_is_left_alone), T(clock_limits_the_part_reports),
	T(ring_clock_and_the_mailbox),
	T(irq_alone_finishes_jobs), T(irq_one_event_per_job), T(irq_event_during_ack), T(irq_late_delivery_beside_the_pump), T(irq_missing_stuck_and_storm), T(irq_hostile_notify_and_hang),
	T(irq_off_across_sleep_and_stop), T(irq_off_touches_nothing), T(irq_pumps_per_job),
};

}  // namespace

int main(int argc, char **argv) {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	const char *kind = getenv("G9_CHIP");           // "tlb": only 4260h drops translations; "slow": contexts are saved late
	tlbRegOnly = kind && !strcmp(kind, "tlb");
	slowSave = kind && !strcmp(kind, "slow");
	measured = kind && !strcmp(kind, "measured");
	withIrq = kind && !strcmp(kind, "irq");
	plant = getenv("G9_PLANT");
	for (auto &t : tests) {
		if (argc > 1 && !strstr(t.name, argv[1])) continue;
		checks = bad = 0;
		t.fn();
		printf("%s  %s  %d checks, %d failed\n", bad ? "FAIL" : "ok", t.name, checks, bad);
		if (bad) failedTests++;
	}
	return failedTests != 0;
}
