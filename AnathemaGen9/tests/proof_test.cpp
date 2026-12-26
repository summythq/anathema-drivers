// The proofs of g9_proof.h against the simulated chip. Without an argument: on a good chip of the kind G9_CHIP names (as g9_test) every
// proof must pass and the model must have nothing to say, and on chips that don't answer a proof must fail. With the argument "broken":
// the core linked in has a fault planted (run.sh does that), and a proof must fail; which one and why is printed.
// SPDX-License-Identifier: MIT
#include "g9_sim.h"
#include "../g9_proof.h"
#include <csignal>
#include <unistd.h>

using namespace g9sim;

namespace {

int bad;
std::vector<std::string> lines;
bool print;

void line(void *, const char *s) {
	lines.push_back(s);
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
	bool good = g9proof::run(ops, cfg, { nullptr, line });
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

void goodChip(const char *kind) {
	Config c;
	bool measured = !strcmp(kind, "measured");
	if (measured) { c.device = 0x3e92; c.revision = 0; c.ggc = 0x01c1; c.border = 65536; }     // as the report of 3e92 has it
	Chip chip(c);
	chip.tlbRegOnly = !strcmp(kind, "tlb");
	chip.slowSave = !strcmp(kind, "slow");
	if (measured) chip.asMeasured();
	Result r = prove(chip);
	check(r.good && r.passed == 11, "all eleven proofs pass");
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
	}
	return bad != 0;
}
