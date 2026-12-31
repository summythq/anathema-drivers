#pragma once
#include <stdint.h>

// Only the P1 panel layout verified at boot. v_baseAddr can have the booter
// flag in bit zero. Never publish a kernel virtual address as PCI memory.
static inline uint64_t p1ConsoleLength(uint32_t vendor, uint32_t device, uint64_t base,
                                       uint64_t width, uint64_t height, uint64_t pitch,
                                       uint64_t depth, uint64_t offset, uint64_t length) {
    if (vendor != 0x8086 || device != 0x7d55 || (base & ~1ULL) != 0x80800000ULL) return 0;
    if (width != 3840 || height != 2400 || pitch != width * 4 || depth != 32 || offset != 0) return 0;
    if (length && length < pitch * height) return 0;
    return pitch * height;
}
