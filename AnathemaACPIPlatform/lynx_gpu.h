// Optional, boot-local PCI inventory for the Lynx internal-panel experiment.
// Leave raw ACPI config access, writes and firmware power management untouched.
#pragma once
#include <stdint.h>

namespace LynxGPU {
enum State : unsigned { Normal, Check, Excluded };

template<class Read>
static bool intelPrimary(Read read) {
    // Firmware's active VGA controller, with both I/O and memory decode.
    if (read(0, 2, 0, 0, 32) != 0x7d558086u ||
        read(0, 2, 0, 0x2c, 32) != 0x223417aau ||
        (read(0, 2, 0, 8, 32) >> 8) != 0x030000u) return false;
    const uint32_t command = read(0, 2, 0, 4, 16);
    return command != 0xffff && (command & 3) == 3;
}

// The downstream bus may first become reachable during bridge enumeration.
// Decide once per root on the first valid vendor/device read, before publishing
// a nub. Never remove a device already admitted to IOPCIFamily.
template<class Read, class Report>
static uint32_t configRead(unsigned &state, unsigned bus, unsigned dev, unsigned fn,
                           unsigned reg, unsigned width, Read read, Report report) {
    if (bus != 1 || dev != 0 || fn != 0)
        return read(bus, dev, fn, reg, width);
    unsigned current = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (current == Check) {
        const uint32_t id = read(1, 0, 0, 0, 32);
        // A link can still be training. Preserve absent/CRS ID reads without
        // a second probe which could expose a newly ready device mid-decision.
        if ((id & 0xffff) == 0xffff || !(id & 0xffff) || id == 0xffff0001u) {
            const uint32_t mask = 0xffffffffu >> (32 - width);
            return reg < 4 ? (id >> (8 * reg)) & mask : mask;
        }
        // Type 0 single-function, class 3D, no I/O, memory or DMA enabled.
        const bool match = id == 0x28b910deu &&
            read(1, 0, 0, 0x2c, 32) == 0x223417aau &&
            (read(1, 0, 0, 8, 32) >> 8) == 0x030200u &&
            read(1, 0, 0, 0x0e, 8) == 0 &&
            (read(1, 0, 0, 4, 16) & 7) == 0 && intelPrimary(read);
        const unsigned decision = match ? Excluded : Normal;
        if (__atomic_compare_exchange_n(&state, &current, decision, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            current = decision;
            report(match);
        }
    }
    if (current == Excluded) return 0xffffffffu >> (32 - width);
    return read(bus, dev, fn, reg, width);
}
} // namespace LynxGPU
