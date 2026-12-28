// Where our part of the global table begins, and where the table is in BAR 0. Shared by the vfio program (g9_vfio.cpp) and the kext
// (kext/AnathemaGen9.cpp); tests/accel_test.cpp runs it on the simulated chip. No operating system, no library: the caller supplies
// the reading of an entry and the memory to work in.
// SPDX-License-Identifier: MIT
#pragma once
#include "g9_regs.h"
#include <stdint.h>

namespace g9border {

constexpr uint64_t BAR0_SIZE = 16u << 20;		// GTTMMADR: registers in the first 2 MB (skl-vol02c, GTTMMADR)
constexpr uint64_t REGISTERS = 2u << 20, GTT_AT = 8u << 20;	// the global table from 8 MB on (same page)
constexpr uint32_t PCI_GGC = 0x50;			// graphics control (skl-vol02c p.759)

// The global table (skl-vol05 p.89): 8 bytes a page. The firmware's picture is read through it, by the display and by the CPU through
// the aperture, which is 256 MB unless the BIOS was set otherwise. We never go below that, whatever the entries say.
constexpr uint32_t FLOOR = (256u << 20) / 4096;
constexpr uint32_t ROUND = (16u << 20) / 4096;
constexpr uint32_t OURS = 8192;				// entries the core may write from the border on; it needs about 4000
constexpr uint32_t RING_REACH = (512u << 20) / 4096;	// ring starts must lie below 512 MB (skl-vol02c p.781)
constexpr uint32_t FILLER = 1024;			// one page in this many entries is a filler, not a picture

struct Found { uint32_t border, pictures, filled, used; };
enum Why { FOUND, MUTE, FULL };				// MUTE: an entry reads all ones; FULL: no safe place for ours

inline void sink(uint64_t *a, uint32_t i, uint32_t n) {
	for (uint32_t c; (c = 2 * i + 1) < n; i = c) {
		if (c + 1 < n && a[c + 1] > a[c]) c++;
		if (a[i] >= a[c]) return;
		uint64_t t = a[i];
		a[i] = a[c];
		a[c] = t;
	}
}

inline void sort(uint64_t *a, uint32_t n) {
	for (uint32_t i = n / 2; i--;) sink(a, i, n);
	while (n > 1) {
		uint64_t t = a[0];
		a[0] = a[--n];
		a[n] = t;
		sink(a, 0, n);
	}
}

// Our part begins behind the last entry the firmware uses, and never below FLOOR. A filler (one page named by very many entries, as a
// firmware may fill what it does not need) doesn't count; a picture names every page once. work: 2 * entries words
template <class Read> Why choose(uint32_t entries, Read rd, uint64_t *work, Found &f) {
	uint64_t *table = work, *sorted = work + entries;	// read once: each read is a trip to the chip
	uint32_t n = 0, fillers = 0;
	f = Found{};
	for (uint32_t i = 0; i < entries; i++) {
		table[i] = rd(i);
		if (table[i] == ~0ull) return MUTE;
		if (table[i] & g9r::PTE_PRESENT) sorted[n++] = table[i];
	}
	sort(sorted, n);
	for (uint32_t i = 0, j = 0; i < n; i = j) {		// the fillers, gathered at the front, in order
		const uint64_t v = sorted[i];
		while (j < n && sorted[j] == v) j++;
		if (j - i >= FILLER) sorted[fillers++] = v;
	}
	for (uint32_t i = 0; i < entries; i++) {
		if (!(table[i] & g9r::PTE_PRESENT)) continue;
		uint32_t lo = 0, hi = fillers;
		while (lo < hi) {
			const uint32_t mid = (lo + hi) / 2;
			if (sorted[mid] < table[i]) lo = mid + 1;
			else hi = mid;
		}
		if (lo < fillers && sorted[lo] == table[i]) f.filled++;
		else {
			f.pictures++;
			f.used = i + 1;
		}
	}
	f.border = ((f.used > FLOOR ? f.used : FLOOR) + ROUND - 1) / ROUND * ROUND;
	if (uint64_t(f.border) + OURS > entries || uint64_t(f.border) + OURS > RING_REACH) return FULL;
	return FOUND;
}

}
