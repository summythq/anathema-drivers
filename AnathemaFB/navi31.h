// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// A PCI family match alone does not distinguish every 7900 board.
static inline bool n31Target(uint16_t vendor, uint16_t device)
{
	return vendor == 0x1002 && device == 0x744c;
}

// Geometry check only. This cannot establish pixel order, tiling or ownership.
static inline const char *n31Check(uint64_t bar, uint64_t size, uint64_t base,
                                  uint64_t width, uint64_t height, uint64_t pitch, uint64_t depth)
{
	if (!bar || !size || size > UINT64_MAX - bar) return "invalid aperture";
	if (base < bar || base - bar >= size) return "console outside aperture";
	if (base & 4095) return "unaligned console";
	if (depth != 32) return "unexpected depth";
	if (!width || !height || !pitch || (pitch & 3) || width > pitch / 4) return "invalid geometry";
	// Bound a page-rounded mapping without overflowing pitch * height.
	uint64_t room = (size - (base - bar)) & ~4095ULL;
	if (height > room / pitch) return "frame exceeds aperture";
	return "geometry fits";
}

// Exact PCI pairs only. The normal anfb policy still decides whether to probe.
enum class DiagGPU { Other, Navi31, Integrated, RTX5070 };
static inline DiagGPU diagGPU(uint16_t vendor, uint16_t device)
{
    if (n31Target(vendor, device)) return DiagGPU::Navi31;
    if (vendor == 0x1002 && device == 0x13c0) return DiagGPU::Integrated;
    if (vendor == 0x10de && device == 0x2f04) return DiagGPU::RTX5070;
    return DiagGPU::Other;
}
static inline unsigned diagBAR(DiagGPU gpu) { return gpu == DiagGPU::RTX5070 ? 1 : 0; }
static inline bool diagEnabled(DiagGPU gpu, uint32_t navi, uint32_t all)
{
    return gpu != DiagGPU::Other && (all == 1 || (gpu == DiagGPU::Navi31 && navi == 1));
}
