// AnathemaXe: the kernel half of a GPU driver for Intel Xe-LP (Gen12) integrated graphics, behind the AnathemaGPU interface
// (NVClean/src/uapi/AnathemaGPU.h, NVClean/docs/GPU-INTERFACE.md). EXPERIMENTAL: it starts only with the boot argument
// anametal (not 0) and matches the chips of shared/xe_chips.h only (most of them never tried). README.md says what works and what does not.
//
// This file is the in-kernel core: the device registers, the GPU's global address space (GGTT), private per-client address
// spaces (PPGTT, four-level page tables), buffer objects, hardware contexts ("channels") on the copy and the render engine,
// batch submission by execlist, engine reset after a hang, cache attributes and timeline sync objects. AnathemaXeClient.inc is
// the user client on top of it.
//
// Not here: interrupts (jobs are retired by polling a sequence number the context stores), the GuC (plain execlist
// submission), power management beyond asking for the top clock, compute and video engines.
//
// Hardware facts: Intel's public documentation and the Linux xe driver (MIT: xe_lrc.c, xe_execlist.c, xe_ggtt.c, xe_vm.c,
// xe_ring_ops.c, regs/xe_engine_regs.h, instructions/xe_mi_commands.h). The code is our own, except two sets of tables that
// are xe's data: xe_lrc_tables.inc (xe_lrc.c) and the cache attributes in programCaches (xe_mocs.c, xe_pat.c).
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include "../NVClean/src/uapi/AnathemaGPU.h"     // MIT

// ---- registers and constants ---------------------------------------------------------------------------------------------
namespace xe {
const uint32_t kBCS = 0x22000;                      // copy engine register base
const uint32_t kGgttOff = 0x800000;                 // GGTT entries live 8 MiB into BAR0
const uint32_t kGfxFlush = 0x101008;
const uint32_t kFwGtCtl = 0xa188, kFwGtAck = 0x130044, kFwRenderCtl = 0xa278, kFwRenderAck = 0x0d84;
const uint64_t kGgttBase = 0x0a000000;              // our window of the GGTT: 160 MiB (AnathemaXeProbe's test jobs use 128 MiB) ...
const uint32_t kGgttPages = 0x4000;                 // ... for 64 MiB, far from the display's surface at the bottom
const uint32_t kRingBytes = 4096;
const uint32_t kMaxTables = 1024;                   // page-table pages per address space (2 MiB each at the leaf: 2 GiB of VA)
const uint32_t kMaxSync = 1024, kMaxPending = 256;
const uint32_t kMaxBo = 4096, kMaxChan = 8, kMaxExecSignals = 4;
const uint64_t kMaxClientPages = 524288;            // 2 GiB of buffers per connection
const uint32_t kPageFlags = 3;                      // present | writable
}

static inline uint32_t R(volatile uint8_t *m, uint32_t off) { return *(volatile uint32_t *)(m + off); }
static inline void W(volatile uint8_t *m, uint32_t off, uint32_t v) { *(volatile uint32_t *)(m + off) = v; }


// ---- pages of memory the GPU may use --------------------------------------------------------------------------------------
// The GPU addresses 39 bits of physical memory (512 GiB); the system hands out single pages wherever it likes, above 4 GiB too
// (the physical-mask argument is not honoured for those), so only that limit is checked. Mapped uncached so the CPU and the GPU
// never disagree.
struct XeMem {
    IOMemoryDescriptor *md;                         // an IOBufferMemoryDescriptor of ours, or a range of a program's memory
    bool user;                                      // the latter: wired while the buffer lives, no kernel address
    uint8_t *va;
    uint32_t pages;
    uint64_t *phys;                                 // physical address of each 4 KiB page
    uint32_t mapped;                                // page table entries that point at it: it may not be freed before they are gone
};

static uint32_t gWhy;                               // why the last memAlloc failed (published by the self-test)
static uint64_t gWhyA, gWhyB;

static XeMem *memAlloc(uint32_t pages, bool contiguous, IOOptionBits cache = kIOMapInhibitCache) {
    gWhy = 0;
    XeMem *m = IONew(XeMem, 1);
    if (!m) { gWhy = 1; return nullptr; }
    bzero(m, sizeof *m);
    IOOptionBits opt = kIODirectionInOut | cache | (contiguous ? kIOMemoryPhysicallyContiguous : 0);
    IOBufferMemoryDescriptor *bmd;
    bmd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opt, (mach_vm_size_t)pages * 4096, 0x7ffffff000ull);
    m->md = bmd;
    if (!m->md) { gWhy = 2; goto fail; }
    m->phys = (uint64_t *)IOMallocZeroData((size_t)pages * sizeof(uint64_t));
    if (!m->phys) { gWhy = 3; goto fail; }
    m->va = (uint8_t *)bmd->getBytesNoCopy();
    if (!m->va) { gWhy = 6; goto fail; }
    m->pages = pages;
    for (uint32_t i = 0; i < pages; i++) {
        addr64_t len = 0;
        uint64_t p = m->md->getPhysicalSegment((uint64_t)i * 4096, &len, kIOMemoryMapperNone);
        if (!p || (p & 0xfff) || p + 4096 > (1ull << 39) || len < 4096) { gWhy = 4; gWhyA = p; gWhyB = len; goto fail; }
        m->phys[i] = p;
        if (contiguous && i && p != m->phys[i - 1] + 4096) { gWhy = 5; gWhyA = p; goto fail; }
    }
    bzero(m->va, (size_t)pages * 4096);
    if (cache == kIOMapCopybackCache) {             // the zeros must be in memory, not only in the CPU cache
        for (size_t o = 0; o < (size_t)pages * 4096; o += 64) __asm__ volatile("clflush %0" :: "m"(m->va[o]));
        __asm__ volatile("mfence" ::: "memory");
    }
    return m;
fail:
    if (m->md) m->md->release();
    if (m->phys) IOFreeData(m->phys, (size_t)pages * sizeof(uint64_t));
    IODelete(m, XeMem, 1);
    return nullptr;
}

// a range of a program's own memory (page aligned): wired and used by the GPU in place
static XeMem *memUser(task_t task, uint64_t addr, uint32_t pages) {
    XeMem *m = IONew(XeMem, 1);
    if (!m) return nullptr;
    bzero(m, sizeof *m);
    m->pages = pages;
    m->user = true;
    m->phys = (uint64_t *)IOMallocZeroData((size_t)pages * sizeof(uint64_t));
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(addr, (mach_vm_size_t)pages * 4096, kIODirectionInOut, task);
    if (!m->phys || !md || md->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        if (md) md->release();
        if (m->phys) IOFreeData(m->phys, (size_t)pages * sizeof(uint64_t));
        IODelete(m, XeMem, 1);
        return nullptr;
    }
    m->md = md;
    for (uint32_t i = 0; i < pages; i++) {
        addr64_t len = 0;
        uint64_t p = md->getPhysicalSegment((uint64_t)i * 4096, &len, kIOMemoryMapperNone);
        if (!p || (p & 0xfff) || p + 4096 > (1ull << 39) || len < 4096) {
            md->complete(kIODirectionInOut);
            md->release();
            IOFreeData(m->phys, (size_t)pages * sizeof(uint64_t));
            IODelete(m, XeMem, 1);
            return nullptr;
        }
        m->phys[i] = p;
    }
    return m;
}

static void memFree(XeMem *m) {
    if (!m) return;
    if (m->user) m->md->complete(kIODirectionInOut);
    m->md->release();
    IOFreeData(m->phys, (size_t)m->pages * sizeof(uint64_t));
    IODelete(m, XeMem, 1);
}

// ---- a private address space (PPGTT) ----------------------------------------------------------------------------------------
struct XeVM {
    XeMem *tables[xe::kMaxTables];
    XeMem **owners[xe::kMaxTables];                 // of a leaf table: the buffer behind each of its 512 entries
    uint32_t nTables;
    uint64_t rootPhys;
    uint64_t *root;
    uint64_t empty[4];      // what an unused entry holds, by the level of its table (0 leaf .. 3 root)
};

static uint64_t *vmTable(XeVM *vm, uint64_t *parent, uint32_t index, uint32_t level, bool create, uint32_t *which) {
    uint64_t e = parent[index];
    if ((e & 1) && e != vm->empty[level + 1]) {
        // an existing table: find its page again by physical address
        uint64_t phys = e & 0x7ffffff000ull;                // bits 38:12
        for (uint32_t i = 0; i < vm->nTables; i++)
            if (vm->tables[i]->phys[0] == phys) { *which = i; return (uint64_t *)vm->tables[i]->va; }
        return nullptr;
    }
    if (!create || vm->nTables >= xe::kMaxTables) return nullptr;
    XeMem *t = memAlloc(1, true);
    if (!t) return nullptr;
    if (!level) {
        XeMem **o = (XeMem **)IOMallocZero(512 * sizeof(XeMem *));
        if (!o) { memFree(t); return nullptr; }
        vm->owners[vm->nTables] = o;
    }
    for (uint32_t i = 0; i < 512; i++) ((uint64_t *)t->va)[i] = vm->empty[level];
    *which = vm->nTables;
    vm->tables[vm->nTables++] = t;
    parent[index] = t->phys[0] | xe::kPageFlags;
    return (uint64_t *)t->va;
}

static XeVM *vmCreate() {
    XeVM *vm = IONew(XeVM, 1);
    if (!vm) return nullptr;
    bzero(vm, sizeof *vm);
    XeMem *r = memAlloc(1, true);
    if (!r) { IODelete(vm, XeVM, 1); return nullptr; }
    vm->tables[vm->nTables++] = r;
    vm->root = (uint64_t *)r->va;
    vm->rootPhys = r->phys[0];
    // one scratch page, and a table of each level that leads only to it
    for (uint32_t level = 0; level < 4; level++) {
        XeMem *s = memAlloc(1, true);
        if (!s) { for (uint32_t i = 0; i < vm->nTables; i++) memFree(vm->tables[i]); IODelete(vm, XeVM, 1); return nullptr; }
        vm->tables[vm->nTables++] = s;
        for (uint32_t i = 0; i < 512; i++) ((uint64_t *)s->va)[i] = level ? vm->empty[level - 1] : 0;
        vm->empty[level] = s->phys[0] | xe::kPageFlags;
    }
    for (uint32_t i = 0; i < 512; i++) vm->root[i] = vm->empty[3];
    return vm;
}

static void vmDestroy(XeVM *vm) {
    if (!vm) return;
    for (uint32_t i = 0; i < vm->nTables; i++) {
        if (XeMem **o = vm->owners[i]) {
            for (uint32_t k = 0; k < 512; k++) if (o[k]) o[k]->mapped--;
            IOFree(o, 512 * sizeof(XeMem *));
        }
        memFree(vm->tables[i]);
    }
    IODelete(vm, XeVM, 1);
}

// map one 4 KiB page at a 48-bit address; unmap writes a non-present entry
static bool vmMap(XeVM *vm, uint64_t va, XeMem *bo, uint32_t boPage) {
    const bool present = bo != nullptr;
    if (va & 0xfff) return false;
    uint64_t top = va >> 47;                        // 48-bit address: plain (top 16 bits zero) or canonical (all ones above bit 46)
    if (top > 1 && top != 0x1ffff) return false;
    va &= 0xffffffffffffull;
    uint32_t t = 0;
    uint64_t *l3 = vm->root;
    uint64_t *l2 = vmTable(vm, l3, (va >> 39) & 511, 2, present, &t);
    if (!l2) return !present;                       // nothing mapped here: unmapping it is a no-op
    uint64_t *l1 = vmTable(vm, l2, (va >> 30) & 511, 1, present, &t);
    if (!l1) return !present;
    uint64_t *l0 = vmTable(vm, l1, (va >> 21) & 511, 0, present, &t);
    if (!l0) return !present;
    const uint32_t e = (va >> 12) & 511;
    XeMem **own = vm->owners[t];
    if (!own) return false;
    l0[e] = present ? (bo->phys[boPage] | xe::kPageFlags) : vm->empty[0];
    if (present) bo->mapped++;
    if (own[e]) own[e]->mapped--;
    own[e] = bo;
    return true;
}

// ---- engines and hardware contexts ("channels") ------------------------------------------------------------------------------
// The compact tables below say which engine registers a context image restores, in order (data from the Linux xe driver, MIT).
typedef uint8_t u8;
#define BIT(n) (1u << (n))
#define NOP(x) (BIT(7) | (x))
#define LRI(count, flags) ((flags) << 6 | (count))
#define POSTED BIT(0)
#define REG(x) ((x) >> 2)
#define REG16(x) (((x) >> 9) | BIT(7)), (((x) >> 2) & 0x7f)
#include "xe_lrc_tables.inc"

// Two switches, both on after a start (sysctl, root; boot-args anxebusy=0 and anxenap=1000: as before):
// debug.anathema_xebusy: WindowServer's Metal may report "scheduled" at submission; the display driver holds the frame until
//   the GPU is through with it (AnathemaFB, "AnathemaFBSurfaceMark").
// debug.anathema_xenap: how long a waiting caller sleeps between two looks at the GPU, in us (1000: IOSleep(1), as before).
static int gXeBusy = 1, gXeNap = 200;
SYSCTL_INT(_debug, OID_AUTO, anathema_xebusy, CTLFLAG_RW | CTLFLAG_LOCKED, &gXeBusy, 0, "scheduled at submission");
SYSCTL_INT(_debug, OID_AUTO, anathema_xenap, CTLFLAG_RW | CTLFLAG_LOCKED, &gXeNap, 0, "us between looks at the gpu");
static void xeSysctls() {
    static volatile UInt32 once;
    if (!OSCompareAndSwap(0, 1, &once)) return;
    PE_parse_boot_argn("anxebusy", &gXeBusy, sizeof gXeBusy);
    PE_parse_boot_argn("anxenap", &gXeNap, sizeof gXeNap);
    sysctl_register_oid(&sysctl__debug_anathema_xebusy);
    sysctl_register_oid(&sysctl__debug_anathema_xenap);
}
// called and returns with the lock held; gives it up meanwhile. Returns the us it asked for.
static uint32_t xeNap(IOLock *lock) {
    const int us = gXeNap;
    if (us < 50 || us >= 1000) {
        IOLockUnlock(lock);
        IOSleep(1);
        IOLockLock(lock);
        return 1000;
    }
    uint64_t end;
    int event;
    clock_interval_to_deadline((uint32_t)us, kMicrosecondScale, &end);
    AbsoluteTime d;
    *(uint64_t *)&d = end;
    IOLockSleepDeadline(lock, &event, d, THREAD_UNINT);
    return (uint32_t)us;
}
#undef BIT
#undef NOP
#undef LRI
#undef POSTED
#undef REG
#undef REG16

struct XeEngineDef {
    const char *name;
    uint32_t base;                                  // engine register base
    uint32_t cls;                                   // engine class in the context descriptor (0 render, 3 copy)
    uint32_t imagePages;                            // engine context image after the status page: 1 (copy) or 13 (render)
    const u8 *layout;
    bool render;                                    // flushes go through PIPE_CONTROL, not MI_FLUSH_DW
};
static const XeEngineDef kEngines[2] = {
    {"BCS0", 0x22000, 3, 1, gen12_xcs_offsets, false},
    {"RCS0", 0x02000, 0, 13, gen12_rcs_offsets, true},
};

// Write the register-state layout of a context image: "load register" commands naming the engine's registers (values left 0),
// ended by MI_BATCH_BUFFER_END. The hardware runs this list when it loads the context.
static void ctxLayout(uint32_t *regs, const u8 *data, uint32_t base) {
    while (*data) {
        if (*data & 0x80) { regs += *data++ & 0x7f; continue; }                 // skip
        uint32_t count = *data & 0x3f, flags = *data >> 6;
        data++;
        *regs++ = (0x22u << 23) | (2 * count - 1) | ((flags & 1) ? (1u << 12) : 0) | (1u << 19);   // MI_LOAD_REGISTER_IMM
        do {
            uint32_t off = 0, v;
            do { v = *data++; off = (off << 7) | (v & 0x7f); } while (v & 0x80);
            regs[0] = base + (off << 2);
            regs += 2;
        } while (--count);
    }
    *regs = (0x0au << 23) | 1;                                                  // MI_BATCH_BUFFER_END
}

// the value slot that follows a register's address in the layout
static uint32_t *ctxSlot(uint32_t *regs, uint32_t pages, uint32_t reg) {
    for (uint32_t i = 0; i + 1 < pages * 1024; i++)
        if (regs[i] == reg) return &regs[i + 1];
    return nullptr;
}

struct XeChan { bool dead;
    XeVM *vm;
    XeMem *mem;                                     // ring, status page, engine context image: 2 + imagePages contiguous pages
    uint32_t engine;                                // index into kEngines
    uint32_t pages;
    uint32_t gg;                                    // GGTT address of the ring page; context address = gg + 0x1000
    uint32_t ggPages;                               // index of the first GGTT page we took
    uint32_t tail;                                  // ring write position, bytes
    uint32_t seqno;                                 // last sequence number submitted
    uint32_t ctxId;
    uint32_t *tailSlot;                             // ring tail in the context image
};

struct XeSync { bool used; uint64_t value; };
struct XePending { bool used; uint32_t sync; uint64_t value; XeChan *chan; uint32_t seqno; uint64_t at; };

class AnathemaXe : public IOService {
    OSDeclareDefaultStructors(AnathemaXe)
public:
    void sampleClock();                           // while a job is being waited for
    void programCaches(bool report);              // MOCS, private PAT, the command streamers' default MOCS
    bool cachesOn = false;
    // speed measurement, totals since load (mach units unless said): render jobs and their GPU ticks between the two
    // timestamps, time spent waiting for a channel's previous job, the submit gap, and callers waiting on syncs
    uint64_t spJobs = 0, spTicks = 0, spBusyWait = 0, spGap = 0, spCallerWait = 0, spCopyJobs = 0, spOverlap = 0;
    uint64_t spTs0 = 0, spAt0 = 0, spTs = 0, spAt = 0, spShown = 0;
    XeChan *spLast[2] = {}, *spPrev = nullptr;
    uint64_t spPrevAt = 0;
    void refuse(const char *why, uint32_t a, uint32_t b);      // kept in the registry: the kernel log is lost on this machine
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    // in-kernel interface (the user client calls these)
    XeVM *vmNew();
    void vmFree(XeVM *vm);
    XeMem *boNew(uint32_t pages, bool writeCombine = false, bool cached = false);
    void boFree(XeMem *bo);
    XeMem *boUser(task_t task, uint64_t addr, uint32_t pages);
    bool vmBind(XeVM *vm, uint64_t va, XeMem *bo, uint32_t boPage, uint32_t pages);
    bool vmUnbind(XeVM *vm, uint64_t va, uint64_t pages);
    XeChan *chanNew(XeVM *vm, uint32_t engine);
    void chanFree(XeChan *ch);
    // run the batches at the given addresses of the channel's address space; when the last one is done, each sync object
    // sigSync[i] reaches sigVal[i] (up to kMaxExecSignals). Returns the sequence number, or 0 on failure.
    uint32_t exec(XeChan *ch, const uint64_t *va, uint32_t n, const uint32_t *sigSync, const uint64_t *sigVal, uint32_t nSig);
    void freqBoost();                               // ask for the GPU's top clock (nothing else raises it without the firmware's power manager)
    bool chanIdle(XeChan *ch);
    uint32_t regRead(uint32_t off);                 // one GPU register, with the GPU awake (only for a short list, see the user client)
    uint32_t syncNew(uint64_t initial);
    uint64_t syncValue(uint32_t h);
    bool syncWait(uint32_t h, uint64_t value, uint64_t timeoutUs);
    void syncFree(uint32_t h);
    void syncSignal(uint32_t h, uint64_t value);
    void syncReset(uint32_t h);
    void userClientSelfTest();

    void selfTest(uint32_t engine);

public:
    bool fwGet();
    void fwPut();
    uint32_t ggAlloc(uint32_t pages);
    void ggFree(uint32_t first, uint32_t pages);
    void ggMap(uint32_t page, uint64_t phys);
    void ggUnmap(uint32_t page);
    void retire();
    char refusals[2048];
    uint32_t refusalN, resets;
    uint32_t clkAsk, clkN, clkMin, clkMax;
    uint64_t clkSum, clkAt, clkShown;
    uint64_t jobN, jobSum, jobMax, jobShown;      // submit to seen finished, mach units
    bool engineInit(uint32_t e);
    void engineReset(uint32_t e);                  // after a hung job
    void note(const char *key, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

    IOPCIDevice *pci;
    IOMemoryMap *map;
    volatile uint8_t *m;
    IOLock *lock;
    uint32_t fwCount;
    bool fwHeld;
    uint64_t ggBitmap[xe::kGgttPages / 64];
    struct EngineState { XeMem *hwsp; uint32_t hwspPage; bool ready; } engs[2];   // global status page of each engine
    bool renderOn;                                  // the render engine may be used (anxerender=0: not)
    uint32_t nextCtx;
    XeSync syncs[xe::kMaxSync];
    XePending pend[xe::kMaxPending];
    XeChan *lastChan;
    XeChan *onEngine[2] = {};                       // the channel each engine was given last
    uint64_t spShared = 0;                          // times a job had to wait for another channel's job
    XeChan *engineBusy(XeChan *ch);
    void hung(XeChan *ch);
    uint64_t lastSubmitNs;                          // when the previous job was handed to the hardware
};

OSDefineMetaClassAndStructors(AnathemaXe, IOService)

void AnathemaXe::note(const char *key, const char *fmt, ...) {
    char buf[640];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    __builtin_va_end(ap);
    pci->setProperty(key, buf);
}

// ---- forcewake: the GPU is only awake for register access while we hold it ---------------------------------------------------
bool AnathemaXe::fwGet() {
    if (fwCount++) return fwHeld;
    W(m, xe::kFwGtCtl, (1u << 16) | 1u);
    W(m, xe::kFwRenderCtl, (1u << 16) | 1u);
    bool gt = false, rd = false;
    for (int us = 0; us < 50000 && !(gt && rd); us += 50) {
        gt = R(m, xe::kFwGtAck) & 1;
        rd = R(m, xe::kFwRenderAck) & 1;
        if (!(gt && rd)) IODelay(50);
    }
    fwHeld = gt && rd;
    return fwHeld;
}

void AnathemaXe::fwPut() {
    if (!fwCount || --fwCount) return;
    W(m, xe::kFwRenderCtl, (1u << 16));
    W(m, xe::kFwGtCtl, (1u << 16));
    fwHeld = false;
}

// ---- GGTT window ---------------------------------------------------------------------------------------------------------------
uint32_t AnathemaXe::ggAlloc(uint32_t pages) {
    for (uint32_t i = 0; i + pages <= xe::kGgttPages; i++) {
        uint32_t k = 0;
        while (k < pages && !(ggBitmap[(i + k) / 64] >> ((i + k) % 64) & 1)) k++;
        if (k == pages) {
            for (k = 0; k < pages; k++) ggBitmap[(i + k) / 64] |= 1ull << ((i + k) % 64);
            return i + 1;                           // 0 means failure
        }
        i += k;
    }
    return 0;
}

void AnathemaXe::ggFree(uint32_t first1, uint32_t pages) {
    uint32_t first = first1 - 1;
    for (uint32_t k = 0; k < pages; k++) ggBitmap[(first + k) / 64] &= ~(1ull << ((first + k) % 64));
}

void AnathemaXe::ggMap(uint32_t page, uint64_t phys) {
    uint32_t o = xe::kGgttOff + (uint32_t)((xe::kGgttBase >> 12) + page) * 8;
    uint64_t pte = phys | 1;
    W(m, o + 4, (uint32_t)(pte >> 32));
    W(m, o, (uint32_t)pte);
}

void AnathemaXe::ggUnmap(uint32_t page) {
    uint32_t o = xe::kGgttOff + (uint32_t)((xe::kGgttBase >> 12) + page) * 8;
    W(m, o, 0);
    W(m, o + 4, 0);
}

// ---- engine start-up -------------------------------------------------------------------------------------------------------------
// The global status page must be set before anything is submitted: its default is GGTT address 0, the display's surface.
bool AnathemaXe::engineInit(uint32_t e) {
    EngineState &es = engs[e];
    if (es.ready) return true;
    const uint32_t base = kEngines[e].base;
    es.hwsp = memAlloc(1, true);
    if (!es.hwsp) return false;
    uint32_t p = ggAlloc(1);
    if (!p) { memFree(es.hwsp); es.hwsp = nullptr; return false; }
    es.hwspPage = p - 1;
    ggMap(es.hwspPage, es.hwsp->phys[0]);
    W(m, xe::kGfxFlush, 1);
    (void)R(m, xe::kGfxFlush);
    if (!fwGet()) { fwPut(); return false; }
    W(m, base + 0x29c, (8u << 16) | 8u);            // GFX_MODE: legacy ring mode off, execlists on (masked bit 3)
    uint32_t gfx = R(m, base + 0x29c);
    uint32_t gg = (uint32_t)xe::kGgttBase + es.hwspPage * 4096;
    W(m, base + 0x80, gg);                          // HWS_PGA
    uint32_t hws = R(m, base + 0x80);
    fwPut();
    if (!(gfx & 8) || hws != gg) return false;
    es.ready = true;
    return true;
}

// A job that never ends stops the engine for everybody: reset just that engine and set its two registers again. The hung
// channel's context is not usable any more; its program gets a lost device and starts over on a new channel.
void AnathemaXe::engineReset(uint32_t e) {
    const uint32_t base = kEngines[e].base, domain = kEngines[e].render ? (1u << 1) : (1u << 2);    // GDRST: render, copy
    if (!fwGet()) { fwPut(); return; }
    W(m, base + 0xd0, (1u << 16) | 1u);             // RING_RESET_CTL: ask the engine to get ready
    for (int us = 0; us < 10000 && !(R(m, base + 0xd0) & 2); us += 10) IODelay(10);
    W(m, 0x941c, domain);                           // GDRST
    for (int us = 0; us < 10000 && (R(m, 0x941c) & domain); us += 10) IODelay(10);
    const uint32_t left = R(m, 0x941c) & domain;
    W(m, base + 0xd0, 1u << 16);
    const uint32_t gg = (uint32_t)xe::kGgttBase + engs[e].hwspPage * 4096;
    W(m, base + 0x29c, (8u << 16) | 8u);
    W(m, base + 0x80, gg);
    (void)R(m, base + 0x80);
    fwPut();
    lastChan = nullptr;
    // every job that was in flight on this engine went with it: count them as over and retire their channels
    for (uint32_t i = 0; i < xe::kMaxPending; i++) {
        XePending &p = pend[i];
        if (!p.used || p.chan->engine != e) continue;
        *(volatile uint32_t *)(p.chan->mem->va + 0x1000) = p.chan->seqno;
        p.chan->dead = true;
    }
    retire();
    programCaches(false);                           // a render reset loses some of them
    refuse(left ? "engine reset did not finish" : "engine reset done", e, ++resets);
}

// ---- address spaces and buffers --------------------------------------------------------------------------------------------------
XeVM *AnathemaXe::vmNew() { return vmCreate(); }
void AnathemaXe::vmFree(XeVM *vm) { vmDestroy(vm); }
XeMem *AnathemaXe::boNew(uint32_t pages, bool writeCombine, bool cached) { return pages ? memAlloc(pages, false, cached ? kIOMapCopybackCache : writeCombine ? kIOMapWriteCombineCache : kIOMapInhibitCache) : nullptr; }
void AnathemaXe::boFree(XeMem *bo) { memFree(bo); }
XeMem *AnathemaXe::boUser(task_t task, uint64_t addr, uint32_t pages) { return pages ? memUser(task, addr, pages) : nullptr; }

bool AnathemaXe::vmBind(XeVM *vm, uint64_t va, XeMem *bo, uint32_t boPage, uint32_t pages) {
    if (!vm || !bo || boPage > bo->pages || pages > bo->pages - boPage) return false;
    for (uint32_t i = 0; i < pages; i++)
        if (!vmMap(vm, va + (uint64_t)i * 4096, bo, boPage + i)) return false;
    return true;
}

bool AnathemaXe::vmUnbind(XeVM *vm, uint64_t va, uint64_t pages) {
    if (!vm) return false;
    // Mesa takes away its whole 8 GiB null heap at once, almost all of it never mapped: a part without a table is one step
    const uint64_t end = va + pages * 4096;
    while (va < end) {
        uint32_t t;
        uint64_t *l2 = vmTable(vm, vm->root, (va >> 39) & 511, 2, false, &t);
        uint64_t *l1 = l2 ? vmTable(vm, l2, (va >> 30) & 511, 1, false, &t) : nullptr;
        uint64_t *l0 = l1 ? vmTable(vm, l1, (va >> 21) & 511, 0, false, &t) : nullptr;
        const uint64_t span = 1ull << (!l2 ? 39 : !l1 ? 30 : 21);
        uint64_t next = (va | (span - 1)) + 1;
        if (next > end) next = end;
        if (!l0) { va = next; continue; }
        for (; va < next; va += 4096)
            if (!vmMap(vm, va, nullptr, 0)) return false;
    }
    return true;
}

// ---- channels -------------------------------------------------------------------------------------------------------------------
XeChan *AnathemaXe::chanNew(XeVM *vm, uint32_t e) {
    if (!vm || e >= 2 || !engineInit(e)) return nullptr;
    const XeEngineDef &ed = kEngines[e];
    XeChan *ch = IONew(XeChan, 1);
    if (!ch) return nullptr;
    bzero(ch, sizeof *ch);
    ch->vm = vm;
    ch->engine = e;
    ch->pages = 2 + ed.imagePages;
    ch->mem = memAlloc(ch->pages, true);
    uint32_t p = ch->mem ? ggAlloc(ch->pages) : 0;
    if (!ch->mem || !p) {
        if (ch->mem) memFree(ch->mem);
        IODelete(ch, XeChan, 1);
        return nullptr;
    }
    ch->ggPages = p - 1;
    for (uint32_t i = 0; i < ch->pages; i++) ggMap(ch->ggPages + i, ch->mem->phys[0] + (uint64_t)i * 4096);
    W(m, xe::kGfxFlush, 1);
    (void)R(m, xe::kGfxFlush);
    ch->gg = (uint32_t)xe::kGgttBase + ch->ggPages * 4096;
    ch->ctxId = ++nextCtx;

    uint32_t *pp = (uint32_t *)(ch->mem->va + 0x1000), *regs = (uint32_t *)(ch->mem->va + 0x2000);
    for (int i = 0; i < 1024; i++) pp[i] = 0x5a5a0000u | i;
    pp[0] = 0;                                      // sequence number of the last finished job
    ctxLayout(regs, ed.layout, ed.base);
    uint32_t *s;
    if ((s = ctxSlot(regs, ed.imagePages, ed.base + 0x244))) *s = 0x00090009;   // context control: restore inhibit | inhibit sync switch (masked)
    if ((s = ctxSlot(regs, ed.imagePages, ed.base + 0x034))) *s = 0;            // ring head
    ch->tailSlot = ctxSlot(regs, ed.imagePages, ed.base + 0x030);               // ring tail
    if (ch->tailSlot) *ch->tailSlot = 0;
    if ((s = ctxSlot(regs, ed.imagePages, ed.base + 0x038))) *s = ch->gg;       // ring start
    if ((s = ctxSlot(regs, ed.imagePages, ed.base + 0x03c))) *s = (xe::kRingBytes - 4096) | 1;   // ring control: size in pages minus one, valid
    uint32_t *pdpHi = ctxSlot(regs, ed.imagePages, ed.base + 0x274), *pdpLo = ctxSlot(regs, ed.imagePages, ed.base + 0x270);
    if (!ch->tailSlot || !pdpHi || !pdpLo) {        // layout table and slots disagree: refuse rather than run a broken context
        for (uint32_t i = 0; i < ch->pages; i++) ggUnmap(ch->ggPages + i);
        ggFree(ch->ggPages + 1, ch->pages);
        memFree(ch->mem);
        IODelete(ch, XeChan, 1);
        return nullptr;
    }
    *pdpHi = (uint32_t)(vm->rootPhys >> 32);        // root of the page table
    *pdpLo = (uint32_t)vm->rootPhys | 3;
    __sync_synchronize();
    return ch;
}

void AnathemaXe::refuse(const char *why, uint32_t a, uint32_t b) {
    char line[200];
    snprintf(line, sizeof line, "#%u %s %08x %08x; ", ++refusalN, why, a, b);
    IOLog("AnathemaXe: refused: %s\n", line);
    size_t have = strlen(refusals), add = strlen(line);
    if (have + add + 1 > sizeof refusals) {              // keep the first half (how it began), drop the oldest of the rest
        have = sizeof refusals / 2;
        refusals[have] = 0;
    }
    strlcpy(refusals + have, line, sizeof refusals - have);
    setProperty("AnathemaXeRefusals", refusals);
}

void AnathemaXe::chanFree(XeChan *ch) {
    if (!ch) return;
    // signals still owed by this channel's jobs: release their slots (they kept pointing at the freed channel and were never
    // given back) and signal them, so that nobody waits for a job that will not be watched any more
    retire();
    for (uint32_t i = 0; i < xe::kMaxPending; i++) {
        XePending &p = pend[i];
        if (!p.used || p.chan != ch) continue;
        refuse("channel freed with a job unfinished, seqno/done", p.seqno, *(volatile uint32_t *)(ch->mem->va + 0x1000));
        if (p.value > syncs[p.sync].value) syncs[p.sync].value = p.value;
        p.used = false;
    }
    if (lastChan == ch) lastChan = nullptr;
    for (int i = 0; i < 2; i++) { if (onEngine[i] == ch) onEngine[i] = nullptr; if (spLast[i] == ch) spLast[i] = nullptr; }
    for (uint32_t i = 0; i < ch->pages; i++) ggUnmap(ch->ggPages + i);
    W(m, xe::kGfxFlush, 1);
    ggFree(ch->ggPages + 1, ch->pages);
    memFree(ch->mem);
    IODelete(ch, XeChan, 1);
}

void AnathemaXe::freqBoost() {
    if (!fwGet()) { fwPut(); return; }
    // RP_STATE_CAP: bits 7:0 = highest clock (RP0), 15:8 = most efficient (RP1), 23:16 = lowest (RPn); units of 50 MHz.
    // The request register (RPNSWREQ) and the status register count in units of 50/3 MHz, so the request is 3 x RP0.
    uint32_t cap = R(m, 0x145998);
    if (!(cap & 0xff)) cap = R(m, 0x138170);
    uint32_t rp0 = cap & 0xff, rpn = (cap >> 16) & 0xff;
    if (rp0 >= 8 && rp0 <= 40 && rpn <= rp0)
        W(m, 0xa008, (rp0 * 3) << 23);              // RPNSWREQ: the clock we ask for
    if (rp0 >= 8 && rp0 <= 40 && rpn <= rp0) clkAsk = (rp0 * 3) << 23;
    IODelay(2000);
    fwPut();
}

// what the GPU really runs at while there is work (RPSTAT1 bits 19:11, units of 50/3 MHz), published in the registry
void AnathemaXe::sampleClock() {
    const uint64_t now = mach_absolute_time();
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(now - clkAt, &ns);
    if (ns < 50000000ull) return;
    clkAt = now;
    if (!fwGet()) { fwPut(); return; }
    const uint32_t mhz = ((R(m, 0x1381b4) >> 11) & 0x1ff) * 50 / 3, ctl = R(m, 0xa024), req = R(m, 0xa008), cap = R(m, 0x145998);
    fwPut();
    if (!clkN || mhz < clkMin) clkMin = mhz;
    if (mhz > clkMax) clkMax = mhz;
    clkSum += mhz; clkN++;
    absolutetime_to_nanoseconds(now - clkShown, &ns);
    if (ns > 2000000000ull) {
        char line[200];
        snprintf(line, sizeof line, "busy clock MHz: avg %llu min %u max %u (%u samples); req %08x cap %08x rpctl %08x",
                 clkSum / clkN, clkMin, clkMax, clkN, req, cap, ctl);
        setProperty("AnathemaXeClock", line);
        clkShown = now;
    }
}

uint32_t AnathemaXe::regRead(uint32_t off) {
    bool ok = fwGet();
    uint32_t v = ok ? R(m, off) : 0xdead0000u;
    fwPut();
    return v;
}

bool AnathemaXe::chanIdle(XeChan *ch) {
    return *(volatile uint32_t *)(ch->mem->va + 0x1000) == ch->seqno;
}

// ---- sync objects ---------------------------------------------------------------------------------------------------------------
uint32_t AnathemaXe::syncNew(uint64_t initial) {
    for (uint32_t i = 0; i < xe::kMaxSync; i++)
        if (!syncs[i].used) { syncs[i].used = true; syncs[i].value = initial; return i; }
    return 0xffffffff;
}

// ---- memory caching ----------------------------------------------------------------------------------------------------------
// Which caches each MOCS index and page attribute uses. Nothing else sets these up here, so the GPU ran with the reset values.
// The values are those of the Linux xe driver for Xe-LP (drivers/gpu/drm/xe/xe_mocs.c, xe_pat.c), which Mesa's indices assume.
// SPDX-License-Identifier: MIT (these tables), Copyright (c) 2022 Intel Corporation
namespace {
struct XeMocs { uint8_t index; uint32_t ctl; uint16_t l3; };
#define LE(c, lrum) ((c) | 1u << 2 | (uint32_t)(lrum) << 4)     // cacheability (3 write-back, 1 uncached), last level cache
const uint16_t kL3WB = 0x30, kL3UC = 0x10;
const XeMocs kMocs[] = {
    {2, LE(3, 3), kL3WB}, {3, LE(1, 0), kL3UC}, {4, LE(1, 0), kL3WB}, {5, LE(3, 3), kL3UC}, {6, LE(3, 1), kL3UC}, {7, LE(3, 1), kL3WB},
    {8, LE(3, 2), kL3UC}, {9, LE(3, 2), kL3WB}, {10, LE(3, 3) | 1u << 6, kL3UC}, {11, LE(3, 3) | 1u << 6, kL3WB},
    {12, LE(3, 1) | 1u << 6, kL3UC}, {13, LE(3, 1) | 1u << 6, kL3WB}, {14, LE(3, 2) | 1u << 6, kL3UC}, {15, LE(3, 2) | 1u << 6, kL3WB},
    {18, LE(3, 3) | 3u << 17, kL3WB}, {19, LE(3, 3) | 7u << 8, kL3WB}, {20, LE(3, 3) | 3u << 8, kL3WB}, {21, LE(3, 3) | 1u << 8, kL3WB},
    {22, LE(3, 3) | 1u << 7 | 3u << 8, kL3WB}, {23, LE(3, 3) | 1u << 7 | 7u << 8, kL3WB},
    {48, LE(3, 3), kL3WB}, {49, LE(1, 0), kL3WB}, {50, LE(3, 3), kL3UC}, {51, LE(1, 0), kL3UC},
    {60, LE(3, 3), kL3UC}, {61, LE(1, 0), kL3WB}, {62, LE(3, 3), kL3UC}, {63, LE(3, 3), kL3UC},
};
#undef LE
const XeMocs &mocsAt(uint32_t index) {
    for (const XeMocs &e : kMocs) if (e.index == index) return e;
    return kMocs[0];                                // an index nobody defines behaves as entry 2
}
}

void AnathemaXe::programCaches(bool report) {
    if (!cachesOn || !fwGet()) { if (cachesOn) fwPut(); return; }
    const uint32_t old2 = R(m, 0x4008), old3 = R(m, 0x400c), oldL3 = R(m, 0xb024), oldPat = R(m, 0x4800), oldCctl = R(m, 0x20c4);
    for (uint32_t i = 0; i < 64; i++) W(m, 0x4000 + i * 4, mocsAt(i).ctl);
    for (uint32_t i = 0; i < 32; i++) W(m, 0xb020 + i * 4, mocsAt(2 * i).l3 | (uint32_t)mocsAt(2 * i + 1).l3 << 16);
    const uint32_t pat[4] = {3, 1, 2, 0};           // write-back, write-combining, write-through, uncached
    for (uint32_t i = 0; i < 4; i++) W(m, 0x4800 + i * 4, pat[i]);
    // what the command streamers themselves read and write (our sequence numbers and timestamps): MOCS 3, uncached
    for (const XeEngineDef &e : kEngines) W(m, e.base + 0xc4, 0x3f7eu << 16 | 3u << 8 | 3u << 1);
    if (report) {
        char line[240];
        snprintf(line, sizeof line, "caches old: mocs2=%x mocs3=%x l3cc1=%x pat0=%x cctl=%x new: mocs2=%x mocs3=%x l3cc1=%x pat0=%x cctl=%x",
                 old2, old3, oldL3, oldPat, oldCctl, R(m, 0x4008), R(m, 0x400c), R(m, 0xb024), R(m, 0x4800), R(m, 0x20c4));
        setProperty("AnathemaXeMocs", line);
        IOLog("AnathemaXe: %s\n", line);
    }
    fwPut();
}

// pending signals whose job has finished
void AnathemaXe::retire() {
    for (uint32_t i = 0; i < xe::kMaxPending; i++) {
        XePending &p = pend[i];
        if (!p.used) continue;
        uint32_t done = *(volatile uint32_t *)(p.chan->mem->va + 0x1000);
        if ((int32_t)(done - p.seqno) >= 0) {
            if (p.value > syncs[p.sync].value) syncs[p.sync].value = p.value;
            p.used = false;
            const uint64_t d = mach_absolute_time() - p.at;
            jobN++; jobSum += d;
            if (d > jobMax) jobMax = d;
        }
    }
}

uint64_t AnathemaXe::syncValue(uint32_t h) {
    if (h >= xe::kMaxSync || !syncs[h].used) return 0;
    retire();
    return syncs[h].value;
}

bool AnathemaXe::syncWait(uint32_t h, uint64_t value, uint64_t timeoutUs) {
    for (uint64_t us = 0;; us += 20) {
        if (syncValue(h) >= value) return true;
        if (us >= timeoutUs) return false;
        IODelay(20);
    }
}

void AnathemaXe::syncFree(uint32_t h) {
    if (h >= xe::kMaxSync) return;
    for (uint32_t i = 0; i < xe::kMaxPending; i++)
        if (pend[i].used && pend[i].sync == h) pend[i].used = false;
    syncs[h].used = false;
    syncs[h].value = 0;
}

void AnathemaXe::syncSignal(uint32_t h, uint64_t value) {
    if (h < xe::kMaxSync && syncs[h].used && value > syncs[h].value) syncs[h].value = value;
}

void AnathemaXe::syncReset(uint32_t h) {
    if (h < xe::kMaxSync && syncs[h].used) syncs[h].value = 0;
}

// ---- submission --------------------------------------------------------------------------------------------------------------------
// Another channel's job that is still running on this channel's engine. Loading a context takes the running one off the engine,
// and nothing puts it back: its job never ends. So a job is only loaded when the engine has nothing left to do.
XeChan *AnathemaXe::engineBusy(XeChan *ch) {
    XeChan *o = onEngine[ch->engine];
    return o && o != ch && !o->dead && !chanIdle(o) ? o : nullptr;
}

// A job that did not end in time: write down what the engine is stuck on, end the job for its waiters, reset the engine.
void AnathemaXe::hung(XeChan *ch) {
    const uint32_t base = kEngines[ch->engine].base;
    fwGet();
    IOLog("AnathemaXe: HANG on engine 0x%x, waiting for seqno %u: HEAD %08x TAIL %08x ACTHD %08x IPEHR %08x EIR %08x\n", base, ch->seqno,
          R(m, base + 0x34), R(m, base + 0x30), R(m, base + 0x74), R(m, base + 0x68), R(m, base + 0xb0));
    refuse("hang: engine/seqno", base, ch->seqno);
    refuse("hang: HEAD/TAIL", R(m, base + 0x34), R(m, base + 0x30));
    refuse("hang: ACTHD/IPEHR", R(m, base + 0x74), R(m, base + 0x68));
    refuse("hang: EIR/done", R(m, base + 0xb0), *(volatile uint32_t *)(ch->mem->va + 0x1000));
    refuse("hang: INSTDONE/EXECLIST_STATUS", R(m, base + 0x6c), R(m, base + 0x234));
    refuse("hang: FAULT_REG/CTX", R(m, 0xcec4), ch->ctxId);
    refuse("hang: FAULT_DATA", R(m, 0xceb8), R(m, 0xcebc));
    fwPut();
    // count the hung job as over, so that its signals arrive, then bring the engine back
    *(volatile uint32_t *)(ch->mem->va + 0x1000) = ch->seqno;
    ch->dead = true;
    retire();
    engineReset(ch->engine);
}

uint32_t AnathemaXe::exec(XeChan *ch, const uint64_t *va, uint32_t n, const uint32_t *sigSync, const uint64_t *sigVal, uint32_t nSig) {
    if (!ch || !n || n > 16 || nSig > xe::kMaxExecSignals || !engs[ch->engine].ready) { refuse("bad job or engine not ready", n, nSig); return 0; }
    __asm__ volatile("sfence" ::: "memory");          // write-combined buffers: push the user's writes out before the GPU can read them
    if (ch->dead) { refuse("job for a channel that hung", ch->ctxId, 0); return 0; }
    const XeEngineDef &ed = kEngines[ch->engine];
    const uint32_t base = ed.base;
    // one job in flight per context: wait for the previous one (and for its context save) before the ring is touched
    const uint64_t spW0 = mach_absolute_time();
    for (int us = 0; !chanIdle(ch); us += 50) {
        if (us > 2000000) {                          // the previous job never finished: say what the engine is stuck on
            hung(ch);
            return 0;
        }
        IODelay(50);
    }
    if (engineBusy(ch)) {                            // one job per engine, whichever channel it belongs to
        spShared++;
        for (int us = 0; XeChan *o = engineBusy(ch); us += 50) {
            if (us > 2000000) { hung(o); break; }    // the other program loses its channel, this one goes on
            IODelay(50);
        }
        IODelay(400);                                // and its context has to be saved
    }
    spBusyWait += mach_absolute_time() - spW0;
    if (ed.render && ch->seqno) {
        const volatile uint64_t *st = (const volatile uint64_t *)(ch->mem->va + 0x1200);
        if (st[1] > st[0] && st[0]) { spJobs++; spTicks += st[1] - st[0]; }
    } else if (!ed.render) spCopyJobs++;
    {   // another channel's job still running on this engine when this one is loaded
        XeChan *&last = spLast[ed.render ? 1 : 0];
        for (uint32_t k = 0; k < 1; k++) if (last && last != ch && last->mem && !chanIdle(last)) spOverlap++;
        last = ch;
    }
    {
        uint64_t now = mach_absolute_time(), since = 0;
        absolutetime_to_nanoseconds(now - spShown, &since);
        if (since > 1000000000ull) {
            uint64_t a = 0, b = 0, c = 0, d = 0, up = 0;
            absolutetime_to_nanoseconds(spBusyWait, &a); absolutetime_to_nanoseconds(spGap, &b);
            absolutetime_to_nanoseconds(spCallerWait, &c); absolutetime_to_nanoseconds(spAt - spAt0, &d);
            absolutetime_to_nanoseconds(now, &up);
            char line[240];
            snprintf(line, sizeof line, "speed up_ms=%llu jobs=%llu gpu_ticks=%llu tick_span=%llu span_us=%llu busywait_us=%llu gap_us=%llu callerwait_us=%llu copy=%llu overlap=%llu shared=%llu",
                     up / 1000000, spJobs, spTicks, spTs - spTs0, d / 1000, a / 1000, b / 1000, c / 1000, spCopyJobs, spOverlap, spShared);
            setProperty("AnathemaXeSpeed", line);
            spShown = now;
        }
    }
    uint32_t slots[xe::kMaxExecSignals];
    retire();                                       // finished jobs give their signal slots back
    if (jobN) {
        uint64_t now = mach_absolute_time(), since = 0, avg = 0, max = 0;
        absolutetime_to_nanoseconds(now - jobShown, &since);
        if (since > 5000000000ull) {
            char line[120];
            absolutetime_to_nanoseconds(jobSum / jobN, &avg);
            absolutetime_to_nanoseconds(jobMax, &max);
            snprintf(line, sizeof line, "%llu jobs, average %llu us, worst %llu us", jobN, avg / 1000, max / 1000);
            setProperty("AnathemaXeJobTimes", line);
            jobShown = now; jobN = jobSum = jobMax = 0;
        }
    }
    for (uint32_t s = 0, k = 0; s < nSig; s++) {
        if (sigSync[s] >= xe::kMaxSync || !syncs[sigSync[s]].used) { refuse("bad sync", sigSync[s], 0); return 0; }
        while (k < xe::kMaxPending && pend[k].used) k++;
        if (k == xe::kMaxPending) { refuse("no free signal slot", nSig, 0); return 0; }
        slots[s] = k++;
    }
    uint32_t need = 4 + 24 + n * 12 + 24 + 24 + 8;       // arbitration, TLB flush, batch starts, sequence number store, slack
    uint32_t *ring = (uint32_t *)ch->mem->va;
    if (ch->tail + need > xe::kRingBytes) {         // pad to the end with no-ops, start again at the top
        for (uint32_t o = ch->tail; o < xe::kRingBytes; o += 4) ring[o / 4] = 0;
        ch->tail = 0;
    }
    uint32_t q = ch->tail / 4;
    ring[q++] = (0x08u << 23) | 1;                  // arbitration on
    // flush the GPU's cached page table entries of this address space (the client may have rebound pages since the last job)
    if (ed.render) {
        const uint32_t drop = cachesOn ? (1u << 29) | (1u << 11) | (1u << 10) | (1u << 4) | (1u << 3) | (1u << 2) : 0;   // read caches
        ring[q++] = (0x3u << 29) | (0x3u << 27) | (0x2u << 24) | 4 | (cachesOn ? 1u << 10 : 0);   // PIPE_CONTROL, 6 dwords; L3 read-only
        ring[q++] = (1u << 18) | (1u << 20) | (3u << 14) | (1u << 24) | drop;  // TLB invalidate | CS stall | timestamp write | GGTT address
        ring[q++] = ch->gg + 0x1200;                // when this job started, in the status page
        ring[q++] = 0; ring[q++] = 0; ring[q++] = 0;
    } else {
        ring[q++] = (0x26u << 23) | (1u << 14) | 2 | (1u << 18);        // MI_FLUSH_DW: store dword, invalidate TLB
        ring[q++] = (ch->gg + 0x1010) | 4;          // scratch dword in the status page, GGTT address
        ring[q++] = 0;
        ring[q++] = 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        ring[q++] = (0x31u << 23) | (1u << 8) | 1;  // MI_BATCH_BUFFER_START in the channel's private address space
        uint64_t canon = va[i] & 0xffffffffffffull;                     // the hardware wants a canonical address
        if (canon & (1ull << 47)) canon |= 0xffff000000000000ull;
        ring[q++] = (uint32_t)canon;
        ring[q++] = (uint32_t)(canon >> 32);
    }
    uint32_t seq = ch->seqno + 1;
    if (ed.render) {                                // wait for the pipeline to drain, then write the sequence number (a qword)
        const uint32_t push = cachesOn ? (1u << 28) | (1u << 12) | (1u << 0) | (1u << 5) | (1u << 7) : 0;   // tile, target, depth, data
        ring[q++] = (0x3u << 29) | (0x3u << 27) | (0x2u << 24) | 4 | (cachesOn ? 1u << 9 : 0);    // and the HDC pipeline
        ring[q++] = (1u << 20) | (3u << 14) | (1u << 24) | push;        // CS stall | timestamp write | GGTT address
        ring[q++] = ch->gg + 0x1208;                // when it ended
        ring[q++] = 0; ring[q++] = 0; ring[q++] = 0;
        ring[q++] = (0x3u << 29) | (0x3u << 27) | (0x2u << 24) | 4;
        ring[q++] = (1u << 20) | (1u << 14) | (1u << 24);               // CS stall | 8-byte write | GGTT address
        ring[q++] = ch->gg + 0x1000;
        ring[q++] = 0;
        ring[q++] = seq;
        ring[q++] = 0;
    } else {
        ring[q++] = (0x20u << 23) | (1u << 22) | 2; // MI_STORE_DATA_IMM, GGTT address, one dword: the sequence number
        ring[q++] = ch->gg + 0x1000;
        ring[q++] = 0;
        ring[q++] = seq;
    }
    while (q & 1) ring[q++] = 0;
    uint32_t newTail = q * 4;
    {   // the previous context must have finished saving itself: that takes well under 400 us after it was submitted, so wait only for
        // whatever is left of that time (a job submitted long ago, or after the caller did other work, costs nothing)
        uint64_t nowAbs = 0, nowNs = 0;
        clock_get_uptime(&nowAbs);
        absolutetime_to_nanoseconds(nowAbs, &nowNs);
        if (lastSubmitNs && nowNs - lastSubmitNs < 400000) {
            const uint64_t g0 = mach_absolute_time();
            IODelay((uint32_t)((400000 - (nowNs - lastSubmitNs)) / 1000) + 1);
            spGap += mach_absolute_time() - g0;
        }
        // tick rate: the start stamp of the previous job of this channel against the time it was submitted
        if (ed.render && ch->seqno) {
            const uint64_t ts = *(const volatile uint64_t *)(ch->mem->va + 0x1200);
            if (ts && ch == spPrev) { if (!spTs0) { spTs0 = ts; spAt0 = spPrevAt; } spTs = ts; spAt = spPrevAt; }
        }
        if (ed.render) { spPrev = ch; spPrevAt = mach_absolute_time(); }
    }
    if (clkAsk && fwGet()) W(m, 0xa008, clkAsk);
    if (clkAsk) fwPut();
    *ch->tailSlot = newTail;                        // new ring tail in the context image
    __sync_synchronize();
    if (!fwGet()) { fwPut(); refuse("forcewake failed", 0, 0); return 0; }
    for (uint32_t s = 0; s < nSig; s++) {
        XePending &p = pend[slots[s]];
        p.used = true; p.sync = sigSync[s]; p.value = sigVal[s]; p.chan = ch; p.seqno = seq; p.at = mach_absolute_time();
    }
    uint32_t lo = (ch->gg + 0x1000) | 1 | (3u << 3) | (1u << 8);   // valid, 64-bit addressing, private address space
    uint32_t hi = (ed.cls << 29) | (ch->ctxId << 5);                // engine class, instance 0, software context id
    W(m, base + 0x510, lo);
    W(m, base + 0x514, hi);
    W(m, base + 0x550, 1);                          // load
    fwPut();
    ch->tail = newTail;
    ch->seqno = seq;
    lastChan = ch;
    onEngine[ch->engine] = ch;
    {
        uint64_t nowAbs = 0;
        clock_get_uptime(&nowAbs);
        absolutetime_to_nanoseconds(nowAbs, &lastSubmitNs);
    }
    return seq;
}

// ---- start / stop ------------------------------------------------------------------------------------------------------------------
bool AnathemaXe::start(IOService *provider) {
    uint32_t anametal = 0;                          // experimental: nothing of the device is touched without it
    if (!PE_parse_boot_argn("anametal", &anametal, sizeof anametal) || !anametal) return false;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci || !IOService::start(provider)) return false;
    map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!map || map->getLength() < 0x1000000) { OSSafeReleaseNULL(map); IOService::stop(provider); return false; }
    m = (volatile uint8_t *)map->getVirtualAddress();
    lock = IOLockAlloc();
    if (!lock) { OSSafeReleaseNULL(map); IOService::stop(provider); return false; }
    pci->setProperty("anathema-xe-driver", "AnathemaXe 0.2 (core + user client)");
    setProperty("IOUserClientClass", "AnathemaXeUserClient");
    setProperty(AGPU_SERVICE_PROPERTY, (uint64_t)AGPU_ABI_MAJOR, 32);
    uint32_t self = 0, render = 0;
    renderOn = true;                                                                              // render channels for user clients
    if (PE_parse_boot_argn("anxerender", &render, sizeof render) && !render) renderOn = false;    // anxerender=0 switches them off
    uint32_t mocs = 1;                                                                            // anmocs=0 leaves the caching as it was
    PE_parse_boot_argn("anmocs", &mocs, sizeof mocs);
    cachesOn = mocs != 0;
    programCaches(true);
    if (PE_parse_boot_argn("anxeself", &self, sizeof self) && (self & 7)) {
        renderOn = self & 4;
        if (self & 1) selfTest(0);
        if (self & 4) selfTest(1);                  // the same 200 jobs on the render engine
        if (self & 2) userClientSelfTest();
    }
    {   // run the GPU at its top clock unless anxefreq=0
        uint32_t fr = 1;
        PE_parse_boot_argn("anxefreq", &fr, sizeof fr);
        if (fr) freqBoost();
    }
    xeSysctls();
    registerService();
    return true;
}

void AnathemaXe::stop(IOService *provider) {
    OSSafeReleaseNULL(map);
    if (lock) { IOLockFree(lock); lock = nullptr; }
    IOService::stop(provider);
}

// ---- self-test -------------------------------------------------------------------------------------------------------------------
void AnathemaXe::selfTest(uint32_t engine) {
    const char *key = engine ? "anathema-xe-selftest-rcs" : "anathema-xe-selftest";
    note("anathema-xe-selftest-stage", "starting");
    XeVM *vm = vmNew();
    XeMem *code = boNew(1), *data = boNew(1);
    if (!vm || !code || !data) { note(key, "FAILED: memory (vm %p code %p data %p) why %u a %llx b %llx", vm, code, data, gWhy, gWhyA, gWhyB); return; }
    // addresses in the private space: code at 0x10000, data at 0x20000 (two pages: one stays unmapped)
    if (!vmBind(vm, 0x10000, code, 0, 1) || !vmBind(vm, 0x20000, data, 0, 1)) { note(key, "FAILED: bind"); return; }
    XeChan *ch = chanNew(vm, engine);
    if (!ch) { note(key, "FAILED: channel"); return; }
    uint32_t sync = syncNew(0);
    uint32_t *c = (uint32_t *)code->va;
    volatile uint32_t *d = (volatile uint32_t *)data->va;
    uint32_t okCount = 0, failAt = 0, got = 0, want = 0;
    const uint32_t rounds = 200;                    // enough for the 4 KiB ring to wrap more than once
    for (uint32_t r = 1; r <= rounds; r++) {
        // batch: store r to data+0, store r*3 to data+8, end
        uint32_t b = 0;
        c[b++] = (0x20u << 23) | 2; c[b++] = 0x20000; c[b++] = 0; c[b++] = r;
        c[b++] = (0x20u << 23) | 2; c[b++] = 0x20008; c[b++] = 0; c[b++] = r * 3;
        c[b++] = (0x0au << 23);
        __sync_synchronize();
        uint64_t addr = 0x10000;
        uint32_t sigS[1] = {sync};
        uint64_t sigV[1] = {r};
        uint32_t seq = exec(ch, &addr, 1, sigS, sigV, 1);
        bool waited = seq && syncWait(sync, r, 1000000);
        if (!seq || !waited || d[0] != r || d[2] != r * 3) {
            failAt = r; got = d[0]; want = r;
            break;
        }
        okCount++;
    }
    uint32_t seqNow = *(volatile uint32_t *)(ch->mem->va + 0x1000);
    note(key, "%s: %u of %u jobs ok; fail at %u (data %08x want %08x); ring tail %u last seqno %u sync %llu",
         okCount == rounds ? "PASSED" : "FAILED", okCount, rounds, failAt, got, want, ch->tail, seqNow, syncs[sync].value);
    // The engine may still hold this context: the memory stays allocated on purpose (nothing is freed after a test).
}

#include "AnathemaXeClient.inc"
