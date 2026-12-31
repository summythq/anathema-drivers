// ACPI Low Power Idle Table, native C-state descriptor. Only the platform
// counter in system memory can demonstrate SLP_S0 residency. The fixed
// hardware (CPU package) counter is a separate measurement.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace LowPower {
struct Counter {
    uint64_t address;
    uint64_t hz;
};

static inline uint64_t little(const uint8_t *p, unsigned count) {
    uint64_t n = 0;
    while (count) n = n * 256 + p[--count];
    return n;
}

// Permit the read only on the firmware layout checked on the P1 Gen 7.
// Avoid mapping an arbitrary address supplied by an unfamiliar table.
static inline bool supported(const uint8_t *table, size_t len, const Counter &c) {
    return table && len >= 36 && !__builtin_memcmp(table + 10, "LENOVOTP-N48  ", 14) &&
           c.address == 0xfe00193c && c.hz == 8197;
}

static inline bool counter(const uint8_t *p, size_t len, Counter &out) {
    out = {};
    if (!p || len < 36 || __builtin_memcmp(p, "LPIT", 4) || little(p + 4, 4) != len) return false;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) sum += p[i];
    if (sum) return false;
    Counter found = {};
    for (size_t at = 36; at < len;) {
        const uint8_t *d = p + at;
        if (len - at < 16) return false;
        size_t bytes = little(d + 4, 4);
        if (bytes < 16 || bytes > len - at) return false;
        at += bytes;
        if (little(d, 4) != 0 || little(d + 12, 4) != 0) continue;
        if (bytes < 56) return false;
        const uint8_t *gas = d + 36;
        if (gas[0] != 0) continue;
        if (found.address) return false;
        // LPIT uses frequency zero for TSC-rate counters. Don't guess it.
        uint64_t pa = little(gas + 4, 8), hz = little(d + 48, 8);
        if (gas[1] != 32 || gas[2] || (gas[3] != 0 && gas[3] != 3) ||
            !pa || (pa & 3) || !hz || hz > UINT32_MAX) return false;
        found = {pa, hz};
    }
    out = found;
    return found.address != 0;
}
}
