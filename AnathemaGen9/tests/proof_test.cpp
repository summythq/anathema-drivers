// The proofs of g9_proof.h against the simulated chip. Without an argument: on a good chip of the kind G9_CHIP names (as g9_test) every
// proof must pass and the model must have nothing to say, and on chips that don't answer a proof must fail. With the argument "broken":
// the core linked in has a fault planted (run.sh does that), and a proof must fail; which one and why is printed.
// SPDX-License-Identifier: MIT
#include "g9_sim.h"
// the proofs hold the core's handle themselves; the owner of the interrupt line needs it too
namespace {
G9 *held;
G9 *heldStart(const G9Ops *ops, const G9Config *cfg, int *err) { return held = g9Start(ops, cfg, err); }
int heldStop(G9 *h) { if (held == h) held = nullptr; return g9Stop(h); }
}
#define g9Start heldStart
#define g9Stop heldStop
#include "../g9_proof.h"
#undef g9Start
#undef g9Stop
#include <csignal>
#include <functional>
#include <unistd.h>

using namespace g9sim;

namespace {

int bad;
std::vector<std::string> lines;
bool print;
std::function<void(const std::string &)> onLine;    // a chip that breaks at a given point of the proofs

void line(void *, const char *s) {
	lines.push_back(s);
	if (onLine) onLine(s);
	if (print) puts(s);
}

std::string first(const char *tag) {
	for (auto &l : lines)
		if (l.rfind(tag, 0) == 0) return l;
	return "";
}

struct Result { bool good; std::string failed; size_t passed, notes; };

bool scribble;		// something writes where no client has a page

Result prove(Chip &chip) {
	lines.clear();
	G9Config cfg = chip.g9cfg();
	chip.call();
	// the proofs make many calls into the core: the model's limit is per call, so each delay starts a new one
	static Chip *self;
	static void (*delay)(void *, uint32_t);
	self = &chip;
	G9Ops ops = chip.ops;
	delay = ops.delay;
	ops.delay = [](void *c, uint32_t us) { self->call(); delay(c, us); };
	static uint32_t *canaryPage;
	static bool (*alloc)(void *, uint32_t, G9Mem *);
	canaryPage = nullptr;
	alloc = ops.alloc;
	if (scribble) {		// the first word in front of the first buffer: the proofs' buffers of one page are the only ones of three
		ops.alloc = [](void *c, uint32_t pages, G9Mem *m) {
			bool ok = alloc(c, pages, m);
			if (ok && pages == 3 && !canaryPage) canaryPage = static_cast<uint32_t *>(m->cpu);
			return ok;
		};
		ops.delay = [](void *c, uint32_t us) {
			self->call();
			if (canaryPage) canaryPage[0] = 0;
			delay(c, us);
		};
	}
	if (chip.cfg.interrupts)		// the owner of the line (SPEC D20)
		chip.onEdge = [&chip] {
			chip.setMaster(false);
			if (held) g9Interrupt(held);
			chip.setMaster(true);
		};
	chip.setMaster(chip.cfg.interrupts);
	bool good = g9proof::run(ops, cfg, { nullptr, line });
	chip.onEdge = nullptr;
	held = nullptr;
	Result r{ good, first("FAILED"), 0, 0 };
	for (auto &l : lines) {
		r.passed += l.rfind("ok ", 0) == 0;
		r.notes += l.rfind("note ", 0) == 0;
	}
	return r;
}

void check(bool ok, const char *what) {
	if (ok) return;
	bad++;
	printf("FAIL  %s\n", what);
}

// what the proofs wrote of the timestamp: the frequency the registers give, and no complaint of their own about its rate
bool clockAgrees(const Chip &chip) {
	bool said = false, moved = false, differs = false;
	for (auto &l : lines) {
		unsigned long long n = 0, us = 0;
		size_t at = l.find("EUs; timestamp ");
		if (at != std::string::npos) said = sscanf(l.c_str() + at, "EUs; timestamp %llu Hz", &n) == 1 && n == chip.timestampHz();
		at = l.find("the timestamp moved ");
		if (at != std::string::npos && sscanf(l.c_str() + at, "the timestamp moved %llu in %llu us", &n, &us) == 2 && us) {
			double hz = (double)n * 1e6 / (double)us, want = (double)chip.counterHz();
			moved = hz > want * 0.95 && hz < want * 1.05;
		}
		differs |= l.find("the timestamp's frequency:") != std::string::npos;
	}
	return said && moved && differs == (chip.timestampHz() != chip.counterHz());
}

// other clocks: the proofs pass on each and say what the chip has, or that the counter disagrees with its registers
void clock(const char *name, uint32_t ctc, uint32_t divide, uint64_t countsAt) {
	Config c;
	c.ctcMode = ctc;
	c.tsDivide = divide;
	Chip chip(c);
	chip.countsAt = countsAt;
	Result r = prove(chip);
	bool ok = r.good && clockAgrees(chip) && chip.violations.empty();
	check(ok, name);
	printf("%s  proofs with %s\n", ok ? "ok" : "FAIL", name);
}

void goodChip(const char *kind) {
	Config c;
	bool measured = !strcmp(kind, "measured");
	if (measured) { c.device = 0x3e92; c.revision = 0; c.ggc = 0x01c1; c.border = 65536; }     // as the report of 3e92 has it
	c.interrupts = !strcmp(kind, "irq");
	Chip chip(c);
	chip.tlbRegOnly = !strcmp(kind, "tlb");
	chip.slowSave = !strcmp(kind, "slow");
	if (measured) chip.asMeasured();
	Result r = prove(chip);
	check(r.good && r.passed == 15, "all fifteen proofs pass");
	for (auto &l : lines) check(l.find("NOT followed") == std::string::npos, "the clock follows what was asked");
	for (const char *name : { "start", "a store by a batch", "16 batches in one job", "two clients, neither sees the other's memory",
	                          "a read-only page stays unchanged", "100 turns", "the ring wraps", "other memory at the same address",
	                          "an endless batch is ended, the other client goes on", "a client's own registers", "sleep and wake", "stop",
	                          "the cache tables", "the render clock", "start again" }) {
		bool ran = false;
		for (auto &l : lines) ran |= l.rfind("ok ", 0) == 0 && l.size() >= strlen(name) && !l.compare(l.size() - strlen(name), std::string::npos, name);
		if (!ran) { bad++; printf("FAIL  the proof \"%s\" did not run\n", name); }
	}
	check(clockAgrees(chip), "the proofs' timestamp notes match the chip's clock");
	check(chip.violations.empty(), "the model has no complaint");
	for (auto &v : chip.violations) printf("  chip: %s\n", v.c_str());
	check(chip.liveDma() == 0 && chip.liveHeap() == 0, "nothing left behind");
	check(chip.displayIntact(), "the display's entries are as before");
	if (!r.good || bad) {
		for (auto &l : lines) puts(l.c_str());
	}
	printf("%s  proofs on the %s chip: %zu passed, %zu notes\n", bad ? "FAIL" : "ok", kind, r.passed, r.notes);
}

// chips that stop answering: a proof must fail and say so
void mute(const char *name, void (*how)(Chip &)) {
	Chip chip;
	how(chip);
	Result r = prove(chip);
	check(!r.good && !r.failed.empty(), name);
	check(chip.displayIntact(), "the display's entries are as before");
	printf("%s  %s -> %s\n", !r.good ? "ok" : "FAIL", name, r.failed.c_str());
}

// a chip that is fine until the proofs have said `when`, and then not: the proof named must fail, with these words
void breaks(const char *name, const char *when, void (*how)(Chip &), const char *expect) {
	Chip chip;
	bool armed = false;
	onLine = [&](const std::string &l) {
		if (!armed && l.find(when) != std::string::npos) { armed = true; how(chip); }
	};
	Result r = prove(chip);
	onLine = nullptr;
	bool ok = armed && !r.good && r.failed.find(expect) != std::string::npos;
	check(ok, name);
	check(chip.displayIntact(), "the display's entries are as before");
	printf("%s  %s -> %s\n", ok ? "ok" : "FAIL", name, r.failed.c_str());
}

}  // namespace

int main(int argc, char **argv) {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	print = getenv("G9_PRINT") != nullptr;
	if (argc > 1 && !strcmp(argv[1], "broken")) {
		// a broken core may run the model into its own limits, or crash: the report of what was said last must survive that
		signal(SIGABRT, [](int) {
			for (size_t i = lines.size() > 3 ? lines.size() - 3 : 0; i < lines.size(); i++) puts(lines[i].c_str());
			_exit(3);
		});
		Chip chip;
		chip.tlbRegOnly = argc > 2 && !strcmp(argv[2], "tlb");
		Result r = prove(chip);
		puts(r.failed.empty() ? "no proof failed" : r.failed.c_str());
		return !r.good && !r.failed.empty() ? 0 : 1;
	}
	const char *kind = getenv("G9_CHIP");
	goodChip(kind ? kind : "usual");
	if (!kind) {
		mute("a chip that is never ready for its reset", [](Chip &c) { c.neverReady = true; });
		mute("a chip whose reset never ends", [](Chip &c) { c.resetStuck = true; });
		mute("a chip that is not there", [](Chip &c) { c.allOnes = true; });
		scribble = true;
		mute("a canary page is written", [](Chip &) {});
		scribble = false;
		breaks("a cache table entry that does not hold", "running: the cache tables", [](Chip &c) { c.stuckReg = 0xc808; }, "the cache tables");
		breaks("an engine that stops at the highest clock", "running: the render clock", [](Chip &c) { c.diesAtStep = c.highStep(); },
		       "the render clock");
		for (int way = 0; way < 4; way++) {
			Config c;
			c.interrupts = true;
			Chip chip(c);
			chip.irqSeries = way & 1;
			chip.irqResetClears = way & 2;
			Result r = prove(chip);
			bool ok = r.good && r.passed == 15 && chip.violations.empty() && chip.handled > 20;
			check(ok, "the proofs with interrupts");
			for (auto &v : chip.violations) printf("  chip: %s\n", v.c_str());
			printf("%s  proofs with interrupts (20A8h %s, a reset %s them): %llu taken\n", ok ? "ok" : "FAIL",
			       way & 1 ? "in series" : "aside", way & 2 ? "clears" : "keeps", (unsigned long long)chip.handled);
		}
		{
			Config c;
			c.ringClock = true;
			Chip chip(c);
			Result r = prove(chip);
			bool ok = r.good && chip.violations.empty() && chip.mailboxTouches;
			check(ok, "the proofs with the ring clock");
			printf("%s  proofs with the ring clock\n", ok ? "ok" : "FAIL");
		}
		{
			Config c;
			c.keepCacheTables = true;
			Chip chip(c);
			Result r = prove(chip);
			bool ok = r.good && r.passed == 15 && chip.violations.empty();
			check(ok, "the proofs with the cache tables left alone");
			printf("%s  proofs with the cache tables left alone\n", ok ? "ok" : "FAIL");
		}
		clock("a 24 MHz crystal", 0x6, 0, 0);
		clock("the divide logic at 12.5 MHz", 0x1, 11 | 1 << 12, 0);
		clock("clock registers that read all ones", 0xffffffff, 0, 0);
		clock("a counter that disagrees with its registers", 0x4, 0, 19200000);
		breaks("7014h is not part of a context", "an endless batch is ended", [](Chip &c) { c.notSaved = 0x7014; },
		       "a client's own registers: register 7014");
		breaks("7008h is not part of a context", "an endless batch is ended", [](Chip &c) { c.notSaved = 0x7008; },
		       "a client's own registers: register 7008");
		breaks("the power is gone again right after the wake", "g9Wake took", [](Chip &c) { c.powerLoss(); }, "sleep and wake");
	}
	return bad != 0;
}
