// The proofs of g9_proof.h on a real chip: takes the graphics device 0000:00:02.0 through Linux's vfio (<linux/vfio.h>, type 1 IOMMU).
// Run by kit-real/gen9-test.sh as root on a live system; the report goes to standard output, every line written through at once, so that
// a frozen PC still leaves what happened before.
// The way to the chip, and what protects the PC, is g9_vfio.h. The whole run takes at most 60 s.
//
// Build on Linux x86-64: g++ -std=c++17 -O2 -Wall -Wextra -static g9_vfio.cpp g9.cpp -o gen9-vfio
// SPDX-License-Identifier: MIT
#include "g9.h"
#include "g9_proof.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if !defined(__linux__) || !defined(__x86_64__)
int main() {
	puts("REFUSED this program needs Linux on a 64 bit Intel PC (x86-64)");
	return 2;
}
#else

#include "g9_vfio.h"

int main(int argc, char **argv) {
	if (argc == 3 && !strcmp(argv[1], "--known")) {		// for the script: no hardware access
		const G9Chip *c = g9Probe(uint16_t(strtoul(argv[2], nullptr, 16)));
		if (!c) return 1;
		puts(c->name);
		return 0;
	}
	if (argc != 1) {
		puts("usage: gen9-vfio [--known <device id>]");
		return 2;
	}
	std::string group = checkSystem();
	installSignals();
	openDevice(group);

	G9Config cfg{};
	G9Ops ops{};
	takeChip(cfg, ops);
	busMaster();
	uint64_t t = nowNs();
	bool good = g9proof::run(ops, cfg, {nullptr, outLine}) && !refusedWrite;
	sayf("note    the proofs took %llu ms", static_cast<unsigned long long>((nowNs() - t) / 1000000));
	alarm(10);		// the way out has its own waits, all bounded
	wayOut(!good);		// after a clean run the core has already stopped the engine itself
	sayf("end     %s", good ? "ALL PASSED" : "FAILED");
	return good ? 0 : 1;
}

#endif
