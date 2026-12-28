// The model driven by hand, without any core: one correct sequence it must accept, and single mistakes it must complain about.
// SPDX-License-Identifier: MIT
#include "g9_sim.h"

using namespace g9sim;

namespace {

int failures = 0, mistake = 0;
bool tlbRegOnly = false, slowSave = false, measured = false, tables = false;
bool M(int n) { return mistake == n; }

struct Hand {
	Chip c;
	G9Ops &o;
	uint32_t next;
	G9Mem hws{}, pt[4]{};
	uint32_t hwsAt = 0;
	struct Ctx { G9Mem img{}, ring{}; uint32_t lrca = 0, ringAt = 0, id = 0, tail = 0; } a, b;
	Buf batch, data, spill;
	static constexpr uint64_t VA = 0x10000;        // batch, data at +1000h

	// the tables are left alone unless a check is about them: this sequence doesn't set them
	Hand() : o(c.ops), next(c.cfg.border + 16) { c.cfg.keepCacheTables = !(mistake == 54 || mistake == 57) && !tables; c.tlbRegOnly = tlbRegOnly; c.slowSave = slowSave; if (measured) c.asMeasured(); }
	uint32_t rd(uint32_t r) { return o.rd(o.ctx, r); }
	void wr(uint32_t r, uint32_t v) { o.wr(o.ctx, r, v); }
	void wait(uint32_t us) { o.delay(o.ctx, us); }
	uint32_t map(G9Mem &m, uint32_t pages, uint32_t mapped) {
		if (!o.alloc(o.ctx, pages, &m)) abort();
		uint32_t at = next * PAGE;
		for (uint32_t i = 0; i < mapped; i++) o.wrPte(o.ctx, next + i, m.bus[i] | 1);
		next += pages + 1;
		return at;
	}
	void setTables() {
		for (uint32_t n = 0; n < 62; n++) wr(0xc800 + 4 * n, n == 1 ? 0x38 : n == 2 ? 0x3b : 0x01);
		for (uint32_t n = 0; n < 31; n++) wr(0xb020 + 4 * n, n == 0 ? 0x00300010 : n == 1 ? 0x00100030 : 0x00100010);
		wr(0xb09c, 0x00000010);                        // entry 63 keeps its default
	}
	void readOnly() { ((uint64_t *)pt[3].cpu)[VA / PAGE + 1] &= ~2ull; }
	void wake() {
		for (uint32_t r : { 0xa188u, 0xa278u, 0xa270u }) wr(r, 0x00010001);
		wait(measured ? 500 : 10);
	}
	void makeContext(Ctx &x, uint32_t id) {
		x.id = id;
		x.lrca = map(x.img, IMAGE_PAGES, M(16) ? 20 : IMAGE_PAGES);
		x.ringAt = map(x.ring, 1, 1);
		uint32_t *r = (uint32_t *)x.img.cpu + 1024;
		auto pair = [r](uint32_t dw, uint32_t reg, uint32_t v) { r[dw] = reg; r[dw + 1] = v; };
		r[1] = 0x1100101b;
		pair(2, 0x2244, 0x00090009);                   // inhibit restore, inhibit synchronous switch (F.L1)
		pair(4, 0x2034, 0);
		pair(6, 0x2030, 0);
		pair(8, 0x2038, x.ringAt);
		pair(10, 0x203c, M(14) ? 0x3 : 0x1);
		r[0x21] = 0x11001011;
		pair(0x30, M(15) ? 0x2278 : 0x2274, (uint32_t)(pt[0].bus[0] >> 32));
		pair(0x32, 0x2270, (uint32_t)pt[0].bus[0]);
		r[0x41] = 0x11000001;
		pair(0x42, 0x20c8, M(35) ? 0x80050088 : 0x80000088);
	}
	void start() {
		if (M(1)) wr(0x229c, 0x80008000);
		if (M(2)) rd(0x2034);
		wake();
		if (M(3)) o.wrPte(o.ctx, 0, 1);
		if (M(4)) o.wrPte(o.ctx, c.g9cfg().entries, 0);
		hwsAt = map(hws, 1, 1);
		for (auto &p : pt)
			if (!o.alloc(o.ctx, 1, &p)) abort();
		batch = c.page();
		data = c.page();
		spill = c.page();
		uint64_t *t[4] = { (uint64_t *)pt[0].cpu, (uint64_t *)pt[1].cpu, (uint64_t *)pt[2].cpu, (uint64_t *)pt[3].cpu };
		for (int i = 0; i < 3; i++) t[i][0] = pt[i + 1].bus[0] | 3;
		t[3][VA / PAGE] = batch.bus | 0x83;             // PAT entry 4
		t[3][VA / PAGE + 1] = data.bus | 0x83;
		wr(0x40e0, 0x00030907);
		wr(0x40e4, 0x3b2b1b0b);
		if (!M(17)) wr(0x2080, hwsAt);
		if (M(5)) wr(0x229c, 0x00010001);
		if (!M(6)) wr(0x229c, 0x80008000);
		wr(0x209c, 0x01000000);
		makeContext(a, 1);
		makeContext(b, 2);
		Cmds w;
		if (M(32) || M(51)) w.waitFor(VA + 0x1004, 1);          // holds the engine inside the batch
		w.store(VA + 0x1000, 0x1234).end();
		memcpy(batch.cpu, w.d.data(), w.d.size() * 4);
	}
	// the ring words of one job, completion value into DW 40h of the global status page
	void job(Ctx &x, uint32_t seq) {
		Cmds r;
		uint32_t inval = 1u << 20 | 1u << 18 | 1u << 11 | 1u << 10 | 1u << 3 | 1u << 2;
		if (M(18)) inval = 1u << 20 | 1u << 18;
		if (M(21)) inval &= ~(1u << 20);
		if (M(22)) inval |= 1u << 4 | 1u << 14;
		if (M(39)) inval |= 1u << 6;
		r.pipe(inval, M(22) ? hwsAt + 0x200 : 0);
		if (M(31)) r.arb(false);
		r.start(VA, !M(19));
		if (M(30)) r.store(x.lrca + 0x204, 1, true).d[r.d.size() - 3] |= 2;
		uint32_t flush = 1u << 20 | 1u << 12 | 1u << 5 | 1u | 1u << 24 | 1u << 14;
		if (M(20)) flush &= ~(1u << 12);
		r.pipe(flush, hwsAt + 0x100, seq).noop();
		uint32_t *ring = (uint32_t *)x.ring.cpu;
		for (uint32_t v : r.d) { ring[x.tail / 4] = v; x.tail = (x.tail + 4) % PAGE; }
		((uint32_t *)x.img.cpu + 1024)[7] = M(13) ? x.tail - 4 : x.tail;
	}
	void elsp(Ctx *e0, Ctx *e1) {
		auto desc = [](Ctx *x) -> uint64_t {
			if (!x) return 0;
			uint32_t lo = x->lrca | 1 | 3 << 3 | 1 << 8;
			if (M(10)) lo ^= 2 << 3;
			if (M(11)) lo |= 2 << 6;
			return (uint64_t)x->id << 32 | lo;
		};
		if (!M(12)) o.barrier(o.ctx);
		uint64_t d0 = desc(e0), d1 = desc(e1);
		if (M(7)) d0 &= ~1ull;
		if (M(9)) d1 = d0;
		wr(0x2230, (uint32_t)(d1 >> 32));
		wr(0x2230, (uint32_t)d1);
		wr(0x2230, (uint32_t)(d0 >> 32));
		wr(0x2230, (uint32_t)d0);
	}
	uint32_t done() { return ((uint32_t *)hws.cpu)[0x40]; }
	void run() {
		start();
		if (M(57)) setTables();
		job(a, 1);
		elsp(&a, nullptr);
		if (M(45) || M(46)) {                          // the batch is done, the engine is still saving
			wait(100);
			if (M(45)) o.free(o.ctx, &a.img);
			else ((uint32_t *)a.img.cpu + 1024)[9] += PAGE;
			wait(1000);
			return;
		}
		if (M(51)) return;
		if (M(8)) elsp(&b, nullptr);
		if (M(32)) {
			wait(20);
			((uint32_t *)a.ring.cpu)[a.tail / 4 - 6] = 0;      // a word of the flush behind the batch
			data.cpu[1] = 1;
		}
		wait(1000);
		job(b, 2);
		elsp(&b, nullptr);
		wait(1000);
		// a again: its saved image is restored
		job(a, 3);
		elsp(&a, nullptr);
		wait(1000);
		if (M(49)) {
			((uint32_t *)a.img.cpu + 1024)[0x43] = 0;      // other slices and EUs, and no force restore
			job(a, 4);
			elsp(&a, nullptr);
			wait(1000);
		}
		if (M(50)) {
			wr(0x24d0, 0x2580);                            // may be opened by a register write, not with a client running
			job(a, 4);
			elsp(&a, nullptr);
			wait(1000);
		}
		if (M(33)) {
			((uint32_t *)a.img.cpu + 1024)[9] += PAGE;
			job(a, 4);
			elsp(&a, nullptr);
			wait(300);
		}
	}
	void stop() {
		for (uint32_t i = c.cfg.border; i < next; i++) o.wrPte(o.ctx, i, 0);
		if (!M(47)) wr(0x4260, 1);
		if (!M(48)) wait(1000);
		for (G9Mem *m : { &hws, &a.img, &a.ring, &b.img, &b.ring, &pt[0], &pt[1], &pt[2], &pt[3] }) o.free(o.ctx, m);
	}
	void reset() {                                     // F.L6 steps 2 and 6
		wr(0x209c, 0x01000100);
		wr(0x20d0, 0x00010001);
		wait(20);
		wr(0x941c, 2);
		wait(measured ? 200 : 50);
	}
	// mistakes made on a chip that has run the sequence
	void after() {
		if (M(23)) o.free(o.ctx, &hws);
		if (M(24)) c.release(data.bus);
		if (M(25)) wr(0x24d0, 0x941c);
		if (M(26)) wr(0x941c, 2);
		if (M(27)) wr(0x941c, 1);
		if (M(28)) wr(0x20d0, 0x00030003);
		if (M(29)) wr(0x2030, 8);
		if (M(34)) wr(0x2ffc, 1);
		if (M(36)) o.free(o.ctx, &pt[3]);
		if (M(37)) { void *p = o.heap(o.ctx, 64); o.unheap(o.ctx, p, 32); }
		if (M(38)) { G9Mem m{}; o.alloc(o.ctx, 1, &m); G9Mem again = m; o.free(o.ctx, &m); o.free(o.ctx, &again); }
		if (M(40)) { c.powerLoss(); rd(0x2034); }
		if (M(41)) wr(0x20b4, 0xfffffffb);
		if (M(42)) wr(0x20c8, 0x80000000);
		if (M(43)) { reset(); wr(0x20d0, 0x00010000); wr(0x941c, 2); }
		if (M(44)) { reset(); wr(0x941c, 2); wait(50); wr(0x941c, 2); }
		if (M(47) || M(48)) stop();
		if (M(63)) rd(0x44308);
		if (M(64)) { c.cfg.interrupts = true; wr(0x44200, 0x80000000); }
		if (M(65)) { c.cfg.interrupts = true; wr(0x4430c, 0x110); }
		if (M(66)) { c.cfg.interrupts = true; wr(0x4440c, 0); }
		if (M(58)) wr(0xa008, 100u << 23);
		if (M(59)) { c.cfg.rpCaps = 0; wr(0xa008, 21u << 23); }
		if (M(60)) rd(0x138124);
		if (M(61)) { c.cfg.ringClock = true; c.cfg.mailbox = 3; wr(0x138124, 0x8000001a); wait(100000); rd(0x138124); }
		if (M(62)) wr(0x4a30, 0x80000000);
		if (M(55)) wr(0xc8f8, 1);
		if (M(56)) wr(0xc800, 1);
		if (M(57)) { wr(0xb020, 0x00300011); job(a, 4); elsp(&a, nullptr); wait(1000); }
		if (M(52)) wr(0x24d4, 0x7014);
		if (M(53)) wr(0x24d0, 0x7304);
		if (M(51)) { wait(1000); wr(0x20d0, 0x00010001); wait(20); wr(0x941c, 2); }
	}
};

const struct { int n; const char *name, *expect; } mistakes[] = {
	{ 1, "register write without force wake", "without force wake" },
	{ 2, "register read without force wake", "without force wake" },
	{ 3, "display's global entry written", "display" },
	{ 4, "global entry beyond the table", "beyond the table" },
	{ 5, "privilege check disabled", "privilege check" },
	{ 6, "list with execlists off", "execlists off" },
	{ 7, "element 0 not valid", "element 0" },
	{ 8, "second list while one is pending", "while one is pending" },
	{ 9, "one context in both elements", "same context" },
	{ 10, "wrong addressing mode", "addressing mode" },
	{ 11, "wrong fault handling", "fault handling" },
	{ 12, "no barrier before submit", "barrier" },
	{ 13, "ring tail not qword aligned", "8 byte aligned" },
	{ 14, "automatic head report", "head report" },
	{ 15, "wrong register in the ring context", "names register" },
	{ 16, "context image of 20 pages", "22 pages" },
	{ 17, "no global status page", "status page" },
	{ 18, "no read-only invalidate before a batch", "read-only cache invalidate" },
	{ 19, "client memory started as privileged", "privileged" },
	{ 20, "switch without flushing writes", "not flushed" },
	{ 21, "TLB invalidate without stall", "TLB invalidate" },
	{ 22, "VF invalidate without null pipe control", "VF invalidate" },
	{ 23, "freed memory the global table points to", "global table points" },
	{ 24, "page released while in the TLB", "released page" },
	{ 25, "GDRST opened to clients", "FORCE_TO_NONPRIV" },
	{ 26, "reset without ready", "without ready" },
	{ 27, "full GPU reset", "only the render engine" },
	{ 28, "ready-for-reset bit written", "RESET_CTRL" },
	{ 29, "ring register written by the CPU", "written by the CPU" },
	{ 30, "misaligned store", "MI_STORE_DATA_IMM" },
	{ 31, "context ends with arbitration off", "arbitration off" },
	{ 32, "ring overwritten before it ran", "overwritten" },
	{ 33, "image changed without force restore", "force restore" },
	{ 34, "register nobody described", "notes don't have" },
	{ 35, "more slices than the fuses leave", "slices" },
	{ 36, "page table freed while the walker holds it", "page table" },
	{ 37, "unheap with the wrong size", "unheap" },
	{ 38, "DMA memory freed twice", "isn't allocated" },
	{ 39, "reserved PIPE_CONTROL bit", "reserved bits" },
	{ 40, "no force wake after power loss", "without force wake" },
	{ 41, "privilege violation unmasked", "unmasked" },
	{ 42, "power clock state by the CPU", "R_PWR_CLK_STATE" },
	{ 43, "GDRST after the request was withdrawn", "without ready" },
	{ 44, "a third GDRST on one request", "without ready" },
	{ 45, "slow save: context image given back early", "switching it out" },
	{ 46, "slow save: context image edited early", "still switching" },
	{ 47, "TLB register only: page table freed without it", "walker may still hold" },
	{ 48, "TLB register only: freed while it is busy", "still busy" },
	{ 49, "image changed and the restore skipped", "force restore" },
	{ 50, "client batch with an open FORCE_TO_NONPRIV slot", "FORCE_TO_NONPRIV opening" },
	{ 51, "busy engine reset without stopping", "busy engine" },
	{ 52, "7014h opened in another slot than 0", "in slot 1" },
	{ 53, "7304h opened in slot 0", "FORCE_TO_NONPRIV opens" },
	{ 54, "client batch with the cache tables as reset left them", "cache table: LLC entry 0" },
	{ 55, "reserved cache table entry written", "reserved for the hardware" },
	{ 56, "cache table written although it is to be left alone", "left alone" },
	{ 57, "skip caching in a cache table", "L3 entry 0" },
	{ 58, "a frequency above the part's highest", "outside the part's limits" },
	{ 59, "a frequency with limits that make no sense", "make no sense" },
	{ 60, "mailbox touched unasked", "no ring clock was asked for" },
	{ 61, "mailbox touched again after it never answered", "long after" },
	{ 62, "a register written that nothing says to", "nothing says to" },
	{ 63, "interrupt register read with interrupts off", "no interrupts were asked for" },
	{ 64, "master interrupt control written by the core", "master" },
	{ 65, "the blitter's half of the enables changed", "blitter's half" },
	{ 66, "a display enable register written", "display interrupt" },
};

void report(const char *name, int checks, int bad) {
	printf("%s  %s  %d checks, %d failed\n", bad ? "FAIL" : "ok", name, checks, bad);
	failures += bad;
}

}  // namespace

int main() {
	{
		mistake = 0;
		Hand h;
		h.run();
		int bad = 0, checks = 0;
		auto check = [&](bool ok, const char *what) { checks++; if (!ok) { bad++; printf("  %s\n", what); } };
		check(h.done() == 3, "three jobs didn't finish");
		check(h.data.cpu[0] == 0x1234, "the batch didn't store");
		check(h.c.typeOf(h.data.bus) == 3, "data page not write back");
		check(h.c.count("restore") >= 3, "contexts not restored");
		check(h.c.count("restore-inhibited") >= 2 && h.c.count("restore") > h.c.count("restore-inhibited"), "saved image not restored");
		check(h.c.count("csb") >= 6, "no status entries");
		check(((uint32_t *)h.hws.cpu)[31] < 6, "status write offset");
		check(h.c.engineIdle(), "engine not idle");
		h.stop();
		check(h.c.liveDma() == 0, "memory left");
		check(h.c.displayIntact(), "display changed");
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		check(h.c.violations.empty(), "the correct sequence was complained about");
		report("model accepts a correct sequence", checks, bad);
	}
	{
		mistake = 0;
		Hand h;
		h.run();
		h.reset();
		h.wr(0x941c, 2);                               // F.L6 step 8
		h.wait(100);
		bool cleared = h.rd(0x941c) == 0;
		h.wr(0x20d0, 0x00010000);
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		int bad = !cleared + !h.c.violations.empty() + (h.c.count("reset") != 2) + (h.c.count("reset-second-gdrst") != 1);
		report("model accepts the second GDRST of F.L6 and counts it", 4, bad);
	}
	for (int kind = 1; kind <= 2; kind++) {
		mistake = 0;
		tlbRegOnly = kind == 1;
		slowSave = kind == 2;
		Hand h;
		h.run();
		bool finished = h.done() == 3;
		h.stop();
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		report(kind == 1 ? "model accepts the sequence with the TLB register only" : "model accepts the sequence with slow saves", 2,
		       !finished + !h.c.violations.empty());
		tlbRegOnly = slowSave = false;
	}
	{
		mistake = 0;
		measured = true;
		Hand h;
		h.run();
		bool finished = h.done() == 3;
		h.wr(0x2080, h.hwsAt);
		uint32_t mimode = ((uint32_t *)h.a.img.cpu + 1024)[0x55];
		h.reset();
		bool regs = h.rd(0x23a0) == 7 && h.rd(0x229c) == 0 && h.rd(0x2080) == 0 && h.rd(0xb118) == 0x40400000 && h.rd(0x7004) == 0x2980 &&
		            h.rd(0x7300) == 0x0800 && h.rd(0xe4f0) == 0xffff0020;
		h.wr(0x20d0, 0x00010000);
		h.stop();
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		report("model accepts the sequence on the measured chip, with its values after a reset", 4,
		       !finished + !regs + (mimode != 0xfeff0000) + !h.c.violations.empty());
		measured = false;
	}
	for (int m = 0; m < 2; m++) {
		measured = m;
		Hand h;
		h.start();
		h.readOnly();
		h.job(h.a, 1);
		h.elsp(&h.a, nullptr);
		h.wait(3000);
		bool ok = h.data.cpu[0] == 0 && (m ? h.done() == 1 && !h.c.count("fault") : h.done() == 0 && h.c.count("fault") == 1);
		report(m ? "measured chip drops a read only write and goes on" : "usual chip faults on a read only write", 1, !ok);
		measured = false;
	}
	{
		mistake = 0;
		Hand h;
		h.start();
		h.wr(0x24d0, 0x7014);                          // SPEC D10
		h.wr(0x24d4, 0x2094);
		h.job(h.a, 1);
		h.elsp(&h.a, nullptr);
		h.wait(1000);
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		report("model accepts 7014h opened in slot 0", 2, (h.done() != 1) + !h.c.violations.empty());
	}
	{
		mistake = 0;
		tables = true;
		Hand h;
		h.start();
		h.setTables();
		h.job(h.a, 1);
		h.elsp(&h.a, nullptr);
		h.wait(1000);
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		report("model accepts the cache tables of SPEC D14", 2, (h.done() != 1) + !h.c.violations.empty());
		tables = false;
	}
	{
		mistake = 0;
		Hand h;
		h.start();
		int bad = 0;
		bad += h.rd(0xa01c) >> 23 != 21;
		h.wr(0xa008, 69u << 23);                       // without the mode: not honoured
		h.wait(1000);
		h.rd(0xa01c);
		bad += h.rd(0xa01c) >> 23 != 21;
		h.wr(0xa168, 0x7fffffff);
		h.wr(0xa024, 0xd92);
		h.wait(100);
		bad += h.rd(0xa01c) >> 23 != 21;               // not at once
		h.wait(1000);
		h.rd(0xa01c);
		bad += h.rd(0xa01c) >> 23 != 69;
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		report("model follows a frequency request only in its mode, after a while", 5, bad + !h.c.violations.empty());
	}
	{
		mistake = 0;
		Hand h;
		h.start();
		h.c.cfg.interrupts = true;
		int n = 0, bad = 0;
		h.c.onEdge = [&] { n++; };
		h.wr(0x44304, 0xfffefeef);                     // notify and context switch of the render engine
		h.wr(0x4430c, 0x00010110);
		h.wr(0x20a8, 0xfffffeef);
		h.c.setMaster(true);
		h.c.event(1 << 4);
		h.c.event(1 << 4);                             // the second is held back
		h.wait(10);
		bad += n != 1;
		h.wr(0x44308, 0x10);
		h.wait(10);
		bad += !(h.rd(0x44308) & 0x10) || n != 2;
		h.c.setMaster(false);
		h.c.setMaster(true);                           // still pending: said again
		h.wait(10);
		bad += n != 3;
		h.wr(0x44308, 0x10);
		h.wait(10);
		bad += (h.rd(0x44308) & 0x10) != 0 || n != 3 || h.rd(0x44200) != 0x80000000u;
		h.c.event(1);                                  // masked
		h.wait(10);
		bad += n != 3;
		for (auto &v : h.c.violations) printf("  violation: %s\n", v.c_str());
		report("model's interrupt registers: queued second event, one message per rise, masks", 5, bad + !h.c.violations.empty());
		h.c.onEdge = nullptr;
	}
	for (auto &m : mistakes) {
		mistake = m.n;
		tlbRegOnly = m.n == 47 || m.n == 48;
		slowSave = m.n == 45 || m.n == 46;
		Hand h;
		h.run();
		h.after();
		bool found = false;
		for (auto &v : h.c.violations) found |= v.find(m.expect) != std::string::npos;
		if (!found) {
			printf("  wanted \"%s\", got %zu complaints\n", m.expect, h.c.violations.size());
			for (auto &v : h.c.violations) printf("    %s\n", v.c_str());
		}
		char name[96];
		snprintf(name, sizeof name, "model complains: %s", m.name);
		report(name, 1, !found);
	}
	return failures != 0;
}
