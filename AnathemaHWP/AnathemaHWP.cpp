// AnathemaHWP: turns on Intel's hardware P-states on processors the kernel has no power management for. The loader shows
// them to the kernel as a Haswell, which had no HWP. Written from Intel's register description.
// Boot-arg anxhwp: 0 or absent = do nothing, 1 = only log the registers, 2 = turn HWP on.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <pexpert/pexpert.h>
#include "hwp.h"

extern "C" {    // com.apple.kpi.unsupported, in no public header
void mp_rendezvous_no_intrs(void (*action)(void *), void *arg);
int cpu_number(void);
int rdmsr_carefully(uint32_t msr, uint32_t *lo, uint32_t *hi);    // 0, or 1 when the MSR faults
}

static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}
struct Msr {
    bool read(uint32_t msr, uint64_t *v) {
        uint32_t lo = 0, hi = 0;
        if (rdmsr_carefully(msr, &lo, &hi)) return false;
        *v = (uint64_t)hi << 32 | lo;
        return true;
    }
    void write(uint32_t msr, uint64_t v) { __asm__ volatile("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32))); }
};

enum { kMaxCpus = 64 };
static HwpRow gRow[kMaxCpus];
static bool gInterrupt, gEpp;

static void look(void *) {
    uint32_t c = (uint32_t)cpu_number(), r[4]; Msr m;
    if (c >= kMaxCpus) return;
    cpuid(0xB, r); gRow[c].apic = r[3];
    cpuid(0x1A, r); gRow[c].kind = r[0] >> 24;      // 0x40 performance core, 0x20 efficiency core, 0 not a hybrid
    hwpLook(m, gRow[c]);
    gRow[c].seen = true;
}
static void apply(void *) {
    uint32_t c = (uint32_t)cpu_number(); Msr m;
    if (c < kMaxCpus) hwpApply(m, gInterrupt, gEpp, gRow[c]);
}

class AnathemaHWP : public IOService {
    OSDeclareDefaultStructors(AnathemaHWP)
    bool asleep = false;
    unsigned resumes = 0;
public:
    bool start(IOService *provider) override;
    IOReturn setPowerState(unsigned long state, IOService *) override;
};
OSDefineMetaClassAndStructors(AnathemaHWP, IOService)

// Info.plist waits for IOBSD: matched earlier, only the boot processor runs yet.
bool AnathemaHWP::start(IOService *provider) {
    uint32_t r[4], mode = 0;
    PE_parse_boot_argn("anxhwp", &mode, sizeof(mode));
    if (mode != 1 && mode != 2) return false;
    cpuid(0, r);
    if (r[0] < 0x1A || r[1] != 0x756e6547) return false;    // "Genu"ineIntel, new enough for the core-type leaf
    cpuid(6, r);
    if (!(r[0] & 1u << 7)) { IOLog("AnathemaHWP: this processor has no HWP\n"); return false; }
    gInterrupt = r[0] & 1u << 8; gEpp = r[0] & 1u << 10;
    if (!IOService::start(provider)) return false;

    mp_rendezvous_no_intrs(look, nullptr);
    if (mode == 2) mp_rendezvous_no_intrs(apply, nullptr);
    int cpus = 0;
    for (int c = 0; c < kMaxCpus; c++) {
        const HwpRow &w = gRow[c];
        if (!w.seen) continue;
        cpus++;
        IOLog("AnathemaHWP: cpu %d apic %u %s: base %u ran %u asked %u turbo %s, hwp was %s, cap 0x%08x request 0x%08x -> 0x%08x\n", c, w.apic,
              w.kind == 0x40 ? "P" : w.kind == 0x20 ? "E" : "?", (unsigned)(w.platform >> 8 & 0xff), (unsigned)(w.status >> 8 & 0xff),
              (unsigned)(w.ctl >> 8 & 0xff), w.misc >> 38 & 1 ? "OFF" : "on", w.enableBefore & 1 ? "on" : "off",
              (unsigned)w.cap, (unsigned)w.requestBefore, (unsigned)w.request);
    }
    if (mode == 1) { IOLog("AnathemaHWP: looked at %d processors, changed nothing (anxhwp=1)\n", cpus); return true; }
    unsigned good = hwpReadbacks(gRow);
    setProperty("AnathemaHWP boot CPUs", cpus, 32);
    setProperty("AnathemaHWP readbacks", good, 32);
    setProperty("AnathemaHWP resumes", resumes, 32);
    IOLog("AnathemaHWP: on, %u of %d processors took the request, energy preference 0x%x\n", good, cpus, gEpp ? kHwpEpp : 0);

    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    PMinit();
    provider->joinPMtree(this);
    registerPowerDriver(this, states, 2);
    makeUsable();
    return true;
}

// System sleep can reset the registers.
IOReturn AnathemaHWP::setPowerState(unsigned long state, IOService *) {
    if (state && asleep) {
        hwpBeginResume(gRow);
        mp_rendezvous_no_intrs(apply, nullptr);
        unsigned good = hwpReadbacks(gRow);
        setProperty("AnathemaHWP readbacks", good, 32);
        setProperty("AnathemaHWP resumes", ++resumes, 32);
        IOLog("AnathemaHWP: resume %u, %u matching requests on boot CPUs\n", resumes, good);
    }
    asleep = !state;
    return IOPMAckImplied;
}
