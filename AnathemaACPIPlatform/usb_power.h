// Passive observation at the PCI root. No register writes, periodic reads,
// work-loop calls or allocation from the config access path.
#pragma once
#include <stdint.h>

namespace UsbPower {
template<class Read>
static unsigned pmcsr(unsigned dev, Read read) {
    if (dev != 0x14 && dev != 0x0d) return 0;
    auto get = [=](unsigned reg, unsigned bits) { return read(0, dev, 0, reg, bits); };
    if (get(0, 32) != (dev == 0x14 ? 0x7e7d8086u : 0x7ec08086u) ||
        get(8, 32) >> 8 != 0x0c0330 || get(0x0e, 8) & 0x7f) return 0;
    unsigned status = get(6, 16);
    if (status == 0xffff || !(status & 0x10)) return 0;
    unsigned cap = get(0x34, 8);
    uint64_t seen = 0;
    while (cap >= 0x40 && cap <= 0xfc && !(cap & 3)) {
        uint64_t bit = 1ULL << (cap / 4);
        if (seen & bit) break;
        seen |= bit;
        unsigned header = get(cap, 16);
        if ((header & 0xff) == 1) return cap <= 0xf8 ? cap + 4 : 0;
        cap = header >> 8;
    }
    return 0;
}

// One atomic snapshot per controller. High half counts changes. Low half
// keeps the last eight distinct consecutive observations, oldest first.
// Codes 1..4 = reads D0..D3, 5..8 = requests D0..D3, 9 = inaccessible.
struct Trace {
    unsigned offset;
    uint64_t history;
    uint64_t snapshot() const { return __atomic_load_n(&history, __ATOMIC_RELAXED); }

    void record(unsigned reg, bool write, unsigned data) {
        if (!offset || reg != offset) return;
        unsigned event = (data & 0xff) == 0xff ? 9 : (write ? 5 : 1) + (data & 3);
        uint64_t old = snapshot();
        do {
            if ((old & 15) == event) return;
            uint64_t next = ((old >> 32) + 1) << 32 | (uint32_t)(old << 4) | event;
            if (__atomic_compare_exchange_n(&history, &old, next, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
        } while (true);
    }
};
}
