// Intel's hardware P-states (HWP, "Speed Shift", CPUID leaf 6 EAX bit 7). The enable bit is the package's, the other
// registers are one set per logical processor. Performance is an abstract 8-bit scale: the processor states its limits in
// the capability register and picks the frequency between the requested minimum and maximum by itself.
#pragma once
#include <stdint.h>

enum {
    kMsrPlatformInfo = 0xCE,       // base ratio 15:8
    kMsrPerfStatus = 0x198,        // running ratio 15:8
    kMsrPerfCtl = 0x199,           // the ratio the system asked for 15:8, ignored once HWP is on
    kMsrMiscEnable = 0x1A0,        // bit 38: turbo off
    kMsrPmEnable = 0x770,          // bit 0, stays set until the next reset
    kMsrHwpCap = 0x771,            // lowest 31:24, most efficient 23:16, guaranteed 15:8, highest 7:0
    kMsrHwpInterrupt = 0x773,      // CPUID leaf 6 EAX bit 8
    kMsrHwpRequest = 0x774,        // energy preference 31:24, desired 23:16, maximum 15:8, minimum 7:0
};

// 0 is performance, 0xff is power saving; 0x80 is what the processor starts with
enum { kHwpEpp = 0x80 };

// The request for a processor with this capability: its whole range, no desired value (the processor decides).
// 0 when the capability makes no sense, as from a hypervisor that answers unknown MSRs with zeros.
static inline uint32_t hwpRequest(uint32_t cap, bool hasEpp) {
    uint32_t lowest = cap >> 24, efficient = cap >> 16 & 0xff, guaranteed = cap >> 8 & 0xff, highest = cap & 0xff;
    if (!lowest || efficient < lowest || guaranteed < lowest || highest < guaranteed || highest < efficient) return 0;
    return (hasEpp ? (uint32_t)kHwpEpp << 24 : 0) | highest << 8 | lowest;
}

struct HwpRow { uint64_t platform, status, ctl, misc, enableBefore, cap, requestBefore, request; uint32_t apic, kind; bool seen, ok; };

// M has read(msr, value *) -> false when the register faults, and write(msr, value).
template <class M> void hwpLook(M &m, HwpRow &r) {
    m.read(kMsrPlatformInfo, &r.platform); m.read(kMsrPerfStatus, &r.status);
    m.read(kMsrPerfCtl, &r.ctl); m.read(kMsrMiscEnable, &r.misc); m.read(kMsrPmEnable, &r.enableBefore);
    if (r.enableBefore & 1) { m.read(kMsrHwpCap, &r.cap); m.read(kMsrHwpRequest, &r.requestBefore); }
}
// Runs on every processor. The capability and request registers may fault until HWP is on, so it is switched on first;
// a processor whose capability makes no sense keeps the request it starts with, which is the full range too.
template <class M> void hwpApply(M &m, bool hasInterrupt, bool hasEpp, HwpRow &r) {
    uint64_t v = 0;
    r.ok = false;
    if (!m.read(kMsrPmEnable, &v)) return;
    if (hasInterrupt && m.read(kMsrHwpInterrupt, &v)) m.write(kMsrHwpInterrupt, 0);    // nothing here handles it
    m.write(kMsrPmEnable, 1);
    if (!m.read(kMsrHwpCap, &r.cap) || !m.read(kMsrHwpRequest, &v)) return;
    if (uint32_t request = hwpRequest((uint32_t)r.cap, hasEpp)) {
        m.write(kMsrHwpRequest, request);
        r.ok = m.read(kMsrHwpRequest, &r.request) && r.request == request;
    }
}

// Compare every pass against the boot CPUs. A CPU absent from the resume
// rendezvous must not retain a successful readback from the preceding pass.
template <unsigned N> void hwpBeginResume(HwpRow (&rows)[N]) {
    for (auto &r : rows) r.ok = false;
}
template <unsigned N> unsigned hwpReadbacks(const HwpRow (&rows)[N]) {
    unsigned n = 0;
    for (const auto &r : rows) if (r.seen && r.ok) n++;
    return n;
}
