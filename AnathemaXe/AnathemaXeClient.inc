// AnathemaXeClient.inc: the user client of AnathemaXe, included at the end of AnathemaXe.cpp (it needs the core's types).
//
// AnathemaGPU 1.x (NVClean/src/uapi/AnathemaGPU.h) for Xe-LP. One connection owns one address space, its buffers, channels and
// sync objects, and gives them all back when it closes.
// Supported: GETPARAM, DEVICE_INFO, VM_INIT, BO_NEW/FROM_USER/INFO/CLOSE/CPU_PREP, VM_BIND (synchronous), CHANNEL_ALLOC/FREE
// (render and copy engine), EXEC, SYNC_*. Everything else: kIOReturnUnsupported. A closed buffer keeps its pages until its last
// mapping in the address space is gone and the jobs submitted before that are over.
//
// Ours, not in the header: AGPU_PARAM_DRIVER says 3; bits 29 and 30 of a new buffer's domain ask for a write-back or a
// write-combined CPU mapping; GETPARAM 0x10000000 | offset reads one of a short list of GPU registers (fuses, clock, timestamp).

// 1.4 of the interface as tools/m27/metal/runtime/agpu.h has it (the shared header here is still 1.3): SURFACE_TWIN also takes
// BUSY / IDLE, with a command buffer's submission number in va
#ifndef AGPU_TWIN_BUSY
#define AGPU_TWIN_BUSY 3u
#define AGPU_TWIN_IDLE 4u
#endif
static const uint32_t kXeAbi = (1u << 16) | 4;

class AnathemaXeUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AnathemaXeUserClient)
public:
    AnathemaXe *dev;
    task_t task;
    bool torn;
    XeVM *vm;
    // after: what each channel must have finished before a closed buffer goes (set once its last mapping is gone: waiting)
    struct Bo { XeMem *mem; bool open, wc, cached, waiting; uint32_t after[xe::kMaxChan]; } *bos;   // kMaxBo entries, allocated apart
    XeChan *chans[xe::kMaxChan];
    bool syncMine[xe::kMaxSync];
    uint64_t pagesUsed;

    using IOUserClient::initWithTask;
    // Only the three-argument form is overridden: IOKit's four-argument form calls it, and overriding both made them call each
    // other for ever (a kernel stack overflow on the first connection).
    bool initWithTask(task_t owningTask, void *securityToken, UInt32 type) override;
    bool start(IOService *provider) override;
    IOReturn clientClose() override;
    IOReturn clientDied() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;

    void teardown();
    void sweep();
    uint32_t nClosing;                              // closed buffers whose pages are still held
    IOReturn call(uint32_t selector, IOExternalMethodArguments *a);
    IOReturn getParam(uint64_t param, uint64_t *out);
    IOReturn surfaceTwin(IOExternalMethodArguments *a);
    IOReturn deviceInfo(IOExternalMethodArguments *a);
    IOReturn vmInit(IOExternalMethodArguments *a);
    IOReturn boNew(IOExternalMethodArguments *a);
    IOReturn boInfo(IOExternalMethodArguments *a);
    IOReturn vmBind(IOExternalMethodArguments *a);
    IOReturn channelAlloc(IOExternalMethodArguments *a);
    IOReturn execCall(IOExternalMethodArguments *a);
    IOReturn syncCall(uint32_t selector, IOExternalMethodArguments *a);
    bool syncValid(uint32_t h) { return h >= 1 && h <= xe::kMaxSync && syncMine[h - 1]; }
    bool waitSyncs(const struct agpu_sync *w, uint32_t n, uint64_t timeoutUs);
};

OSDefineMetaClassAndStructors(AnathemaXeUserClient, IOUserClient)

// read memory of the calling task (the kernel's own task for the in-kernel test)
static IOReturn userRead(task_t task, uint64_t addr, void *dst, size_t len) {
    if (!len) return kIOReturnSuccess;
    if (!addr) return kIOReturnBadArgument;
    if (task == kernel_task) { memcpy(dst, (const void *)(uintptr_t)addr, len); return kIOReturnSuccess; }   // a caller inside the kernel
    IOMemoryDescriptor *d = IOMemoryDescriptor::withAddressRange(addr, len, kIODirectionOut, task);
    if (!d) return kIOReturnVMError;
    IOReturn r = d->prepare();
    if (r == kIOReturnSuccess) {
        if (d->readBytes(0, dst, len) != len) r = kIOReturnVMError;
        d->complete();
    }
    d->release();
    return r;
}

// structure input
struct InBuf {
    const uint8_t *p;
    uint32_t n;
};
static IOReturn inGet(IOExternalMethodArguments *a, InBuf &b) {
    b.p = nullptr; b.n = 0;
    if (a->structureInputDescriptor) return kIOReturnBadArgument;      // more than a page: no call here is that big
    if (!a->structureInput) return kIOReturnBadArgument;
    b.p = (const uint8_t *)a->structureInput; b.n = a->structureInputSize;
    return kIOReturnSuccess;
}

static const uint64_t kHandleBase = 0x1000;          // BO map handles (the memory type of IOConnectMapMemory64) start here

bool AnathemaXeUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type) {
    if (type != AGPU_CLIENT_TYPE) return false;
    if (!IOUserClient::initWithTask(owningTask, securityToken, type)) return false;
    task = owningTask;
    bos = (Bo *)IOMallocZero(sizeof(Bo) * xe::kMaxBo);
    return bos != nullptr;
}

bool AnathemaXeUserClient::start(IOService *provider) {
    dev = OSDynamicCast(AnathemaXe, provider);
    return dev && IOUserClient::start(provider);
}

IOReturn AnathemaXeUserClient::clientClose() {
    teardown();
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}
IOReturn AnathemaXeUserClient::clientDied() { return clientClose(); }
void AnathemaXeUserClient::free() {
    teardown();
    if (bos) { IOFree(bos, sizeof(Bo) * xe::kMaxBo); bos = nullptr; }
    IOUserClient::free();
}

void AnathemaXeUserClient::teardown() {
    if (!dev || !dev->lock) return;
    IOLockLock(dev->lock);
    if (torn) { IOLockUnlock(dev->lock); return; }
    torn = true;                                    // calls that are waiting without the lock see it when they have it again
    bool idle = true;
    for (uint32_t i = 0; i < xe::kMaxChan; i++) {
        if (!chans[i]) continue;
        for (int us = 0; !dev->chanIdle(chans[i]); us += 100) {
            if (us > 2000000) { idle = false; break; }
            IODelay(100);
        }
    }
    // a context that did not stop keeps its pages: the GPU may still write them
    if (idle) {
        IODelay(500);
        for (uint32_t i = 0; i < xe::kMaxChan; i++) if (chans[i]) { dev->chanFree(chans[i]); chans[i] = nullptr; }
        if (vm) { dev->vmFree(vm); vm = nullptr; }
        for (uint32_t i = 0; i < xe::kMaxBo; i++) if (bos[i].mem) { dev->boFree(bos[i].mem); bos[i].mem = nullptr; }
    }
    for (uint32_t i = 0; i < xe::kMaxSync; i++) if (syncMine[i]) { dev->syncFree(i); syncMine[i] = false; }
    IOLockUnlock(dev->lock);
}

// Free the closed buffers that nothing reaches any more: no page table entry points at them, and every job that was submitted
// before the last entry went is over (each job starts by dropping the GPU's cached page table entries).
void AnathemaXeUserClient::sweep() {
    for (uint32_t h = 0, left = nClosing; h < xe::kMaxBo && left; h++) {
        Bo &b = bos[h];
        if (!b.mem || b.open) continue;
        left--;
        if (b.mem->mapped) { b.waiting = false; continue; }
        if (!b.waiting) {
            for (uint32_t i = 0; i < xe::kMaxChan; i++) b.after[i] = chans[i] ? chans[i]->seqno : 0;
            b.waiting = true;
        }
        bool over = true;
        for (uint32_t i = 0; i < xe::kMaxChan && over; i++)
            if (chans[i]) over = (int32_t)(*(volatile uint32_t *)(chans[i]->mem->va + 0x1000) - b.after[i]) >= 0;
        if (!over) continue;
        pagesUsed -= b.mem->pages;
        dev->boFree(b.mem);
        b.mem = nullptr; b.waiting = false;
        nClosing--;
    }
}

IOReturn AnathemaXeUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
    if (!dev || type < kHandleBase || type >= kHandleBase + xe::kMaxBo) return kIOReturnBadArgument;
    IOLockLock(dev->lock);
    IOReturn r = kIOReturnNotFound;
    if (!torn) {
        Bo &b = bos[type - kHandleBase];
        if (b.mem && b.open && !b.mem->user) {
            *options = b.cached ? kIOMapCopybackCache : b.wc ? kIOMapWriteCombineCache : kIOMapInhibitCache;   // the same cache mode the pages were allocated with
            b.mem->md->retain();
            *memory = b.mem->md;
            r = kIOReturnSuccess;
        }
    }
    IOLockUnlock(dev->lock);
    return r;
}

IOReturn AnathemaXeUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) {
    if (!a || !dev) return kIOReturnNotReady;
    if (selector == AGPU_SURFACE_TWIN) return surfaceTwin(a);      // without the driver's lock: nothing of the GPU's is touched
    return call(selector, a);
}

// Only the display server (_windowserver, or root), only BUSY / IDLE. A twin is never offered: 0 for every other op.
IOReturn AnathemaXeUserClient::surfaceTwin(IOExternalMethodArguments *a) {
    const struct agpu_surface_twin *t = (const struct agpu_surface_twin *)a->structureInput;
    if (!t || a->structureInputSize != sizeof *t || !a->scalarOutput || a->scalarOutputCount < 1) return kIOReturnBadArgument;
    if (!t->surface_id || t->op > AGPU_TWIN_IDLE || t->pad) return kIOReturnBadArgument;
    const uid_t uid = kauth_cred_getuid(kauth_cred_get());
    if (uid != 0 && uid != 88) return kIOReturnNotPrivileged;
    a->scalarOutput[0] = 0;
    if (t->op != AGPU_TWIN_BUSY && t->op != AGPU_TWIN_IDLE) return kIOReturnSuccess;
    if (!t->va) return kIOReturnBadArgument;
    if (t->op == AGPU_TWIN_BUSY && !gXeBusy) return kIOReturnNoResources;         // the layer waits for its GPU instead
    static IOService *volatile gFB;                                               // the framebuffer stays for good
    IOService *fb = gFB;
    if (!fb) {
        OSDictionary *m = IOService::serviceMatching("AnathemaFB");
        fb = m ? IOService::copyMatchingService(m) : nullptr;
        if (m) m->release();
        if (!fb) return kIOReturnNoResources;
        if (!OSCompareAndSwapPtr(nullptr, fb, (void *volatile *)&gFB)) { fb->release(); fb = gFB; }
    }
    const OSSymbol *name = OSSymbol::withCStringNoCopy("AnathemaFBSurfaceMark");
    if (!name) return kIOReturnNoResources;
    uint64_t seq = t->va;
    const IOReturn r = fb->callPlatformFunction(name, false, (void *)(uintptr_t)t->surface_id, &seq,
                                                (void *)(uintptr_t)(t->op == AGPU_TWIN_BUSY), nullptr);
    name->release();
    return r == kIOReturnSuccess ? r : kIOReturnNoResources;
}

IOReturn AnathemaXeUserClient::getParam(uint64_t p, uint64_t *out) {
    IOPCIDevice *pci = dev->pci;
    switch (p) {
    case AGPU_PARAM_PCI_VENDOR: *out = pci->configRead16(kIOPCIConfigVendorID); break;
    case AGPU_PARAM_PCI_DEVICE: *out = pci->configRead16(kIOPCIConfigDeviceID); break;
    case AGPU_PARAM_BUS_TYPE: *out = 2; break;
    case AGPU_PARAM_FB_SIZE: *out = 0; break;
    case AGPU_PARAM_CHIPSET_ID: *out = pci->configRead16(kIOPCIConfigDeviceID); break;   // not a nouveau chipset number
    case AGPU_PARAM_GRAPH_UNITS: *out = 0; break;
    case AGPU_PARAM_PTIMER_TIME: *out = 0; break;
    case AGPU_PARAM_EXEC_PUSH_MAX: *out = 16; break;
    case AGPU_PARAM_VRAM_BAR_SIZE: *out = 0; break;
    case AGPU_PARAM_VRAM_USED: *out = 0; break;
    case AGPU_PARAM_HAS_VMA_TILEMODE: *out = 0; break;
    case AGPU_PARAM_ABI_VERSION: *out = kXeAbi; break;            // what is implemented, not what the header has
    case AGPU_PARAM_FEATURES: *out = AGPU_FEATURE_SYNC_TIMELINE | AGPU_FEATURE_EXEC | AGPU_FEATURE_COPY_QUEUE; break;
    case AGPU_PARAM_DRIVER: *out = 3; break;                     // proposed AGPU_DRIVER_ANATHEMAXE
    case AGPU_PARAM_VA_KERNEL_START: *out = 0x7fffc0000000ull; break;
    case AGPU_PARAM_VA_BITS: *out = 48; break;
    case AGPU_PARAM_BIND_ALIGN: *out = 4096; break;
    case AGPU_PARAM_GPFIFO_ENTRIES: *out = 256; break;
    case AGPU_PARAM_SYNC_MAX: *out = 16; break;
    case AGPU_PARAM_BIND_OPS_MAX: *out = 256; break;
    case AGPU_PARAM_SURFACE_FENCE_BUDGET_NS: case AGPU_PARAM_SURFACE_FENCE_PENALTY_NS: *out = 0; break;
    default:
        if ((p & 0xff000000ull) == 0x10000000ull) {       // ours: 0x10000000 | register offset = read that register (a short list only)
            static const uint32_t ok[] = { 0xc058, 0x138170, 0x9138, 0x913c, 0x9144, 0x9118, 0x9134, 0x138144, 0xa008, 0xa01c, 0x145998, 0xa014, 0xa024 };
            uint32_t off = (uint32_t)(p & 0xffffff);
            for (uint32_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
                if (ok[i] == off) { *out = dev->regRead(off); return kIOReturnSuccess; }
        }
        return kIOReturnBadArgument;
    }
    return kIOReturnSuccess;
}

IOReturn AnathemaXeUserClient::deviceInfo(IOExternalMethodArguments *a) {
    if (!a->structureOutput || a->structureOutputSize < sizeof(struct agpu_device_info)) return kIOReturnBadArgument;
    struct agpu_device_info *i = (struct agpu_device_info *)a->structureOutput;
    bzero(i, sizeof *i);
    IOPCIDevice *pci = dev->pci;
    uint16_t id = pci->configRead16(kIOPCIConfigDeviceID);
    i->chipset = id;
    i->platform = AGPU_PLATFORM_IGP;
    i->vendor_id = pci->configRead16(kIOPCIConfigVendorID);
    i->device_id = id;
    i->subsystem_vendor_id = pci->configRead16(kIOPCIConfigSubSystemVendorID);
    i->subsystem_id = pci->configRead16(kIOPCIConfigSubSystemID);
    i->pci_bus = pci->getBusNumber(); i->pci_dev = pci->getDeviceNumber(); i->pci_func = pci->getFunctionNumber();
    i->revision = pci->configRead8(kIOPCIConfigRevisionID);
    snprintf(i->name, sizeof i->name, "Intel Xe-LP graphics (8086:%04x)", id);
    snprintf(i->chip, sizeof i->chip, "Xe-LP");
    a->structureOutputSize = sizeof *i;
    return kIOReturnSuccess;
}

IOReturn AnathemaXeUserClient::vmInit(IOExternalMethodArguments *a) {
    InBuf in; IOReturn r = inGet(a, in);
    if (r) return r;
    if (in.n < sizeof(struct agpu_vm_init)) return kIOReturnBadArgument;
    if (vm) return kIOReturnExclusiveAccess;
    vm = dev->vmNew();
    return vm ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn AnathemaXeUserClient::boNew(IOExternalMethodArguments *a) {
    if (!vm) return kIOReturnNotReady;
    InBuf in; IOReturn r = inGet(a, in);
    if (r) return r;
    if (in.n < sizeof(struct agpu_bo_new) || !a->structureOutput || a->structureOutputSize < sizeof(struct agpu_bo_new)) return kIOReturnBadArgument;
    struct agpu_bo_new n;
    memcpy(&n, in.p, sizeof n);
    if (!(n.info.domain & AGPU_BO_DOMAIN_GART)) return kIOReturnUnsupported;      // no video memory on an integrated GPU
    if (!n.info.size) return kIOReturnBadArgument;
    if (n.info.size > xe::kMaxClientPages * 4096) return kIOReturnNoSpace;
    uint64_t pages = (n.info.size + 4095) / 4096;
    sweep();
    if (pages > xe::kMaxClientPages || pagesUsed + pages > xe::kMaxClientPages) return kIOReturnNoSpace;
    uint32_t h = 0;
    while (h < xe::kMaxBo && bos[h].mem) h++;
    if (h == xe::kMaxBo) return kIOReturnNoResources;
    const bool wc = (n.info.domain & (1u << 30)) != 0;       // ours: write-combined CPU mapping (fast writes, slow reads)
    const bool cached = (n.info.domain & (1u << 29)) != 0;   // ours: write-back CPU mapping (fast reads and writes)
    XeMem *mem = dev->boNew((uint32_t)pages, wc, cached);
    if (!mem) return kIOReturnNoMemory;
    bos[h].mem = mem; bos[h].open = true; bos[h].wc = wc; bos[h].cached = cached;
    pagesUsed += pages;
    n.info.handle = h + 1;
    n.info.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE;
    n.info.size = pages * 4096;
    n.info.offset = 0;
    n.info.map_handle = kHandleBase + h;
    n.info.tile_mode = 0; n.info.tile_flags = 0;
    memcpy(a->structureOutput, &n, sizeof n);
    a->structureOutputSize = sizeof n;
    return kIOReturnSuccess;
}

IOReturn AnathemaXeUserClient::boInfo(IOExternalMethodArguments *a) {
    if (!a->scalarInput || a->scalarInputCount < 1 || !a->structureOutput || a->structureOutputSize < sizeof(struct agpu_bo_info)) return kIOReturnBadArgument;
    uint64_t h = a->scalarInput[0];
    if (h < 1 || h > xe::kMaxBo || !bos[h - 1].mem || !bos[h - 1].open) return kIOReturnNotFound;
    struct agpu_bo_info i;
    bzero(&i, sizeof i);
    i.handle = (uint32_t)h; i.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE;
    i.size = (uint64_t)bos[h - 1].mem->pages * 4096; i.map_handle = kHandleBase + h - 1;
    memcpy(a->structureOutput, &i, sizeof i);
    a->structureOutputSize = sizeof i;
    return kIOReturnSuccess;
}

IOReturn AnathemaXeUserClient::vmBind(IOExternalMethodArguments *a) {
    if (!vm) return kIOReturnNotReady;
    InBuf in; IOReturn r = inGet(a, in);
    if (r) return r;
    if (in.n < sizeof(struct agpu_vm_bind)) return kIOReturnBadArgument;
    struct agpu_vm_bind b;
    memcpy(&b, in.p, sizeof b);
    if (b.flags & AGPU_VM_BIND_RUN_ASYNC) return kIOReturnUnsupported;
    if (b.sig_count || b.wait_count) return kIOReturnUnsupported;     // syncs only go with the asynchronous form
    if (!b.op_count || b.op_count > 256) return kIOReturnBadArgument;
    size_t bytes = (size_t)b.op_count * sizeof(struct agpu_vm_bind_op);
    struct agpu_vm_bind_op *ops = (struct agpu_vm_bind_op *)IOMallocData(bytes);
    if (!ops) return kIOReturnNoMemory;
    r = userRead(task, b.op_ptr, ops, bytes);
    // every operation is checked before any is done
    for (uint32_t i = 0; r == kIOReturnSuccess && i < b.op_count; i++) {
        struct agpu_vm_bind_op &o = ops[i];
        if ((o.addr & 4095) || (o.range & 4095) || !o.range || o.range > (1ull << 47) || o.addr >> 48 || o.addr + o.range > (1ull << 48)) { r = kIOReturnBadArgument; break; }
        if (o.op == AGPU_VM_BIND_OP_MAP) {
            if ((o.flags & AGPU_VM_BIND_SPARSE) || (o.flags & AGPU_VM_BIND_KIND_MASK)) { r = kIOReturnUnsupported; break; }
            if (o.handle < 1 || o.handle > xe::kMaxBo || !bos[o.handle - 1].mem || !bos[o.handle - 1].open) { r = kIOReturnNotFound; break; }
            const uint64_t size = (uint64_t)bos[o.handle - 1].mem->pages * 4096;
            if ((o.bo_offset & 4095) || o.range > size || o.bo_offset > size - o.range) { r = kIOReturnBadArgument; break; }
        } else if (o.op == AGPU_VM_BIND_OP_UNMAP) {
            if (o.flags & AGPU_VM_BIND_SPARSE) { r = kIOReturnUnsupported; break; }
        } else { r = kIOReturnBadArgument; break; }
    }
    for (uint32_t i = 0; r == kIOReturnSuccess && i < b.op_count; i++) {
        struct agpu_vm_bind_op &o = ops[i];
        bool ok = o.op == AGPU_VM_BIND_OP_MAP
            ? dev->vmBind(vm, o.addr, bos[o.handle - 1].mem, (uint32_t)(o.bo_offset / 4096), (uint32_t)(o.range / 4096))
            : dev->vmUnbind(vm, o.addr, o.range / 4096);
        if (!ok) r = kIOReturnNoMemory;
    }
    sweep();                                        // closed buffers may have lost their last mapping
    IOFreeData(ops, bytes);
    return r;
}

IOReturn AnathemaXeUserClient::channelAlloc(IOExternalMethodArguments *a) {
    if (!vm) return kIOReturnNotReady;
    if (!a->structureOutput || a->structureOutputSize < sizeof(struct agpu_channel_alloc)) return kIOReturnBadArgument;
    InBuf in; IOReturn r = inGet(a, in);
    if (r) return r;
    if (in.n < sizeof(struct agpu_channel_alloc)) return kIOReturnBadArgument;
    struct agpu_channel_alloc c;
    memcpy(&c, in.p, sizeof c);
    uint32_t engine;
    if (c.tt_ctxdma_handle == AGPU_ENGINE_RUNLIST_CE) engine = 0;                    // copy engine
    else if (c.tt_ctxdma_handle == AGPU_ENGINE_RUNLIST_GR && dev->renderOn) engine = 1;   // render engine
    else return kIOReturnUnsupported;
    uint32_t id = 0;
    while (id < xe::kMaxChan && chans[id]) id++;
    if (id == xe::kMaxChan) return kIOReturnNoResources;
    chans[id] = dev->chanNew(vm, engine);
    if (!chans[id]) return kIOReturnNoMemory;
    c.channel = (int32_t)id;
    memcpy(a->structureOutput, &c, sizeof c);
    a->structureOutputSize = sizeof c;
    return kIOReturnSuccess;
}

// wait (bounded) until every sync point of the list has its value
bool AnathemaXeUserClient::waitSyncs(const struct agpu_sync *w, uint32_t n, uint64_t timeoutUs) {
    const uint64_t t0 = mach_absolute_time();
    for (uint64_t us = 0;; us += 20) {
        bool all = true;
        for (uint32_t i = 0; i < n && all; i++) {
            uint64_t want = (w[i].flags & AGPU_SYNC_TYPE_MASK) == AGPU_SYNC_TIMELINE ? w[i].timeline_value : 1;
            if (!syncValid(w[i].handle)) return false;
            if (dev->syncValue(w[i].handle - 1) < want) all = false;
        }
        if (torn) return false;
        if (all) { if (us) dev->spCallerWait += mach_absolute_time() - t0; return true; }
        if (us >= timeoutUs) return false;
        if (us < 400) {
            IOLockUnlock(dev->lock);
            IODelay(20);
            IOLockLock(dev->lock);
        } else us += xeNap(dev->lock) - 20;
        dev->sampleClock();
    }
}

IOReturn AnathemaXeUserClient::execCall(IOExternalMethodArguments *a) {
    InBuf in; IOReturn r = inGet(a, in);
    if (r) return r;
    if (in.n < sizeof(struct agpu_exec)) return kIOReturnBadArgument;
    struct agpu_exec e;
    memcpy(&e, in.p, sizeof e);
    if (e.channel >= xe::kMaxChan || !chans[e.channel]) { dev->refuse("no such channel", e.channel, 0); return kIOReturnNotFound; }
    if (!e.push_count || e.push_count > 16 || e.sig_count > xe::kMaxExecSignals || e.wait_count > 16) { dev->refuse("bad counts", e.push_count, (e.sig_count << 16) | e.wait_count); return kIOReturnBadArgument; }
    struct agpu_exec_push pushes[16];
    struct agpu_sync waits[16], sigs[xe::kMaxExecSignals];
    r = userRead(task, e.push_ptr, pushes, e.push_count * sizeof pushes[0]);
    if (r == kIOReturnSuccess && e.wait_count) r = userRead(task, e.wait_ptr, waits, e.wait_count * sizeof waits[0]);
    if (r == kIOReturnSuccess && e.sig_count) r = userRead(task, e.sig_ptr, sigs, e.sig_count * sizeof sigs[0]);
    if (r) { dev->refuse("could not read the job", r, 0); return r; }
    for (uint32_t i = 0; i < e.wait_count; i++) if (!syncValid(waits[i].handle)) { dev->refuse("wait on a sync it does not own", waits[i].handle, e.wait_count); return kIOReturnNotFound; }
    uint32_t sigIdx[xe::kMaxExecSignals];
    uint64_t sigVal[xe::kMaxExecSignals];
    for (uint32_t i = 0; i < e.sig_count; i++) {
        if (!syncValid(sigs[i].handle)) { dev->refuse("signal of a sync it does not own", sigs[i].handle, e.sig_count); return kIOReturnNotFound; }
        sigIdx[i] = sigs[i].handle - 1;
        sigVal[i] = (sigs[i].flags & AGPU_SYNC_TYPE_MASK) == AGPU_SYNC_TIMELINE ? sigs[i].timeline_value : 1;
    }
    uint64_t va[16];
    for (uint32_t i = 0; i < e.push_count; i++) {
        if ((pushes[i].va & 3) || (pushes[i].va >> 48 && (pushes[i].va >> 47) != 0x1ffff) || !pushes[i].va_len) { dev->refuse("bad batch address", (uint32_t)pushes[i].va, (uint32_t)(pushes[i].va >> 32)); return kIOReturnBadArgument; }
        va[i] = pushes[i].va;
    }
    if (!waitSyncs(waits, e.wait_count, 5000000)) { dev->refuse("wait timed out", e.wait_count, waits[0].handle); return kIOReturnTimeout; }
    // another program's job is on the engine: let it finish, with the lock open so that everybody else can go on
    for (uint32_t us = 0; us < 100000 && !torn && chans[e.channel] && dev->engineBusy(chans[e.channel]);) {
        if (us < 400) {
            IOLockUnlock(dev->lock);
            IODelay(20);
            IOLockLock(dev->lock);
            us += 20;
        } else us += xeNap(dev->lock);
    }
    // the lock was open while waiting: the channel or a sync may be gone
    if (torn || !chans[e.channel]) return kIOReturnNotReady;
    for (uint32_t i = 0; i < e.sig_count; i++) if (!syncValid(sigs[i].handle)) return kIOReturnNotFound;
    return dev->exec(chans[e.channel], va, e.push_count, sigIdx, sigVal, e.sig_count) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn AnathemaXeUserClient::syncCall(uint32_t selector, IOExternalMethodArguments *a) {
    switch (selector) {
    case AGPU_SYNC_CREATE: {
        if (!a->scalarInput || a->scalarInputCount < 1 || !a->scalarOutput || a->scalarOutputCount < 1) return kIOReturnBadArgument;
        uint32_t i = dev->syncNew(a->scalarInput[0]);
        if (i == 0xffffffff) { dev->refuse("out of syncs", xe::kMaxSync, 0); return kIOReturnNoResources; }
        syncMine[i] = true;
        a->scalarOutput[0] = i + 1;
        return kIOReturnSuccess;
    }
    case AGPU_SYNC_DESTROY: {
        if (!a->scalarInput || a->scalarInputCount < 1 || !syncValid((uint32_t)a->scalarInput[0])) return kIOReturnNotFound;
        uint32_t i = (uint32_t)a->scalarInput[0] - 1;
        dev->syncFree(i); syncMine[i] = false;
        return kIOReturnSuccess;
    }
    default: break;
    }
    InBuf in; IOReturn r = inGet(a, in);
    if (r) return r;
    if (selector == AGPU_SYNC_SIGNAL) {
        uint32_t n = in.n / sizeof(struct agpu_sync_point);
        if (!n || n > 16) return kIOReturnBadArgument;
        const struct agpu_sync_point *p = (const struct agpu_sync_point *)in.p;
        for (uint32_t i = 0; i < n; i++) if (!syncValid(p[i].handle)) return kIOReturnNotFound;
        for (uint32_t i = 0; i < n; i++) dev->syncSignal(p[i].handle - 1, p[i].value);
        return kIOReturnSuccess;
    }
    if (selector == AGPU_SYNC_QUERY) {
        uint32_t n = in.n / sizeof(uint32_t);
        if (!n || n > 16 || !a->structureOutput || a->structureOutputSize < n * sizeof(uint64_t)) return kIOReturnBadArgument;
        const uint32_t *h = (const uint32_t *)in.p;
        uint64_t *out = (uint64_t *)a->structureOutput;
        for (uint32_t i = 0; i < n; i++) {
            if (!syncValid(h[i])) return kIOReturnNotFound;
            out[i] = dev->syncValue(h[i] - 1);
        }
        a->structureOutputSize = n * sizeof(uint64_t);
        return kIOReturnSuccess;
    }
    if (selector == AGPU_SYNC_RESET) {
        uint32_t n = in.n / sizeof(uint32_t);
        const uint32_t *h = (const uint32_t *)in.p;
        if (!n || n > 16) return kIOReturnBadArgument;
        for (uint32_t i = 0; i < n; i++) if (!syncValid(h[i])) return kIOReturnNotFound;
        for (uint32_t i = 0; i < n; i++) dev->syncReset(h[i] - 1);
        return kIOReturnSuccess;
    }
    // AGPU_SYNC_WAIT: agpu_sync_wait then count agpu_sync_point entries; out: index of a point that was reached
    if (in.n < sizeof(struct agpu_sync_wait) || !a->scalarOutput || a->scalarOutputCount < 1) return kIOReturnBadArgument;
    struct agpu_sync_wait w;
    memcpy(&w, in.p, sizeof w);
    if (!w.count || w.count > 16 || in.n < sizeof w + w.count * sizeof(struct agpu_sync_point)) return kIOReturnBadArgument;
    struct agpu_sync_point pts[16];
    memcpy(pts, in.p + sizeof w, w.count * sizeof pts[0]);
    for (uint32_t i = 0; i < w.count; i++) if (!syncValid(pts[i].handle)) return kIOReturnNotFound;
    uint64_t timeoutUs = w.timeout_ns == UINT64_MAX ? UINT64_MAX : w.timeout_ns / 1000;
    const uint64_t t0 = mach_absolute_time();
    for (uint64_t us = 0;; us += 20) {
        uint32_t reached = 0, which = 0;
        if (torn) return kIOReturnAborted;
        for (uint32_t i = 0; i < w.count; i++) {
            uint64_t want = pts[i].value ? pts[i].value : 1;
            if (!syncValid(pts[i].handle)) return kIOReturnNotFound;
            if (dev->syncValue(pts[i].handle - 1) >= want) { if (!reached) which = i; reached++; }
        }
        bool done = (w.flags & AGPU_SYNC_WAIT_ALL) ? reached == w.count : reached > 0;
        if (done && us) dev->spCallerWait += mach_absolute_time() - t0;
        if (done) { a->scalarOutput[0] = (w.flags & AGPU_SYNC_WAIT_ALL) ? 0 : which; return kIOReturnSuccess; }
        if (timeoutUs != UINT64_MAX && us >= timeoutUs) return kIOReturnTimeout;
        if (us < 400) {
            IOLockUnlock(dev->lock);
            IODelay(20);
            IOLockLock(dev->lock);
        } else us += xeNap(dev->lock) - 20;
        dev->sampleClock();
    }
}

IOReturn AnathemaXeUserClient::call(uint32_t selector, IOExternalMethodArguments *a) {
    IOLockLock(dev->lock);
    if (torn) { IOLockUnlock(dev->lock); return kIOReturnNotReady; }
    IOReturn r = kIOReturnUnsupported;
    switch (selector) {
    case AGPU_GETPARAM:
        r = (a->scalarInput && a->scalarInputCount >= 1 && a->scalarOutput && a->scalarOutputCount >= 1) ? getParam(a->scalarInput[0], &a->scalarOutput[0]) : kIOReturnBadArgument;
        break;
    case AGPU_DEVICE_INFO: r = deviceInfo(a); break;
    case AGPU_CLASS_LIST: a->structureOutputSize = 0; r = kIOReturnSuccess; break;             // Intel has no object classes
    case AGPU_VM_INIT: r = vmInit(a); break;
    case AGPU_VM_BIND: r = vmBind(a); break;
    case AGPU_EXEC: r = execCall(a); break;
    case AGPU_CHANNEL_ALLOC: r = channelAlloc(a); break;
    case AGPU_CHANNEL_FREE: {
        uint64_t c = a->scalarInput && a->scalarInputCount ? a->scalarInput[0] : 99;
        if (c >= xe::kMaxChan || !chans[c]) { r = kIOReturnNotFound; break; }
        bool idle = true;
        for (int us = 0; !dev->chanIdle(chans[c]); us += 100) { if (us > 2000000) { idle = false; break; } IODelay(100); }
        if (!idle) { r = kIOReturnBusy; break; }
        dev->chanFree(chans[c]); chans[c] = nullptr;
        for (uint32_t k = 0; k < xe::kMaxBo; k++) bos[k].after[c] = 0;       // a new channel in this place counts from 0
        sweep();
        r = kIOReturnSuccess;
        break;
    }
    case AGPU_BO_NEW: r = boNew(a); break;
    case AGPU_BO_FROM_USER: {
        InBuf in; r = inGet(a, in);
        if (r) break;
        struct agpu_bo_from_user u;
        const bool ok = vm && in.n >= sizeof u && a->structureOutput && a->structureOutputSize >= sizeof(struct agpu_bo_info);
        if (ok) memcpy(&u, in.p, sizeof u);
        if (!ok || !u.size || (u.address & 4095) || (u.size & 4095)) { r = kIOReturnBadArgument; break; }
        const uint64_t pages = u.size / 4096;
        sweep();
        if (pages > xe::kMaxClientPages || pagesUsed + pages > xe::kMaxClientPages) { r = kIOReturnNoSpace; break; }
        uint32_t h = 0;
        while (h < xe::kMaxBo && bos[h].mem) h++;
        if (h == xe::kMaxBo) { r = kIOReturnNoResources; break; }
        XeMem *mem = dev->boUser(task, u.address, (uint32_t)pages);
        if (!mem) { r = kIOReturnVMError; break; }
        bos[h].mem = mem; bos[h].open = true; bos[h].wc = false; bos[h].cached = true;
        pagesUsed += pages;
        struct agpu_bo_info i;
        bzero(&i, sizeof i);
        i.handle = h + 1; i.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_USER; i.size = u.size;
        memcpy(a->structureOutput, &i, sizeof i);
        a->structureOutputSize = sizeof i;
        r = kIOReturnSuccess;
        break;
    }
    case AGPU_BO_INFO: r = boInfo(a); break;
    case AGPU_BO_CLOSE: {
        uint64_t h = a->scalarInput && a->scalarInputCount ? a->scalarInput[0] : 0;
        if (h < 1 || h > xe::kMaxBo || !bos[h - 1].mem || !bos[h - 1].open) { r = kIOReturnNotFound; break; }
        bos[h - 1].open = false;                      // its pages go when no page table entry and no running job can reach them;
        nClosing++;                                   // a CPU mapping the program still has keeps its own reference
        sweep();
        r = kIOReturnSuccess;
        break;
    }
    case AGPU_BO_CPU_PREP: {
        bool busy = false;
        for (uint32_t i = 0; i < xe::kMaxChan; i++) if (chans[i] && !dev->chanIdle(chans[i])) busy = true;
        uint64_t flags = a->scalarInputCount >= 2 ? a->scalarInput[1] : 0;
        if (busy && (flags & AGPU_BO_CPU_PREP_NOWAIT)) { r = kIOReturnBusy; break; }
        for (int us = 0; busy && us < 5000000; us += 100) {
            busy = false;
            for (uint32_t i = 0; i < xe::kMaxChan; i++) if (chans[i] && !dev->chanIdle(chans[i])) busy = true;
            if (busy) { IOLockUnlock(dev->lock); IODelay(100); IOLockLock(dev->lock); }
            if (torn) { busy = false; break; }
        }
        r = busy ? kIOReturnTimeout : kIOReturnSuccess;
        break;
    }
    case AGPU_SYNC_CREATE: case AGPU_SYNC_DESTROY: case AGPU_SYNC_SIGNAL: case AGPU_SYNC_QUERY: case AGPU_SYNC_RESET: case AGPU_SYNC_WAIT:
        r = syncCall(selector, a);
        break;
    default:
        r = selector >= AGPU_SELECTOR_LIMIT ? kIOReturnBadArgument : kIOReturnUnsupported;
    }
    IOLockUnlock(dev->lock);
    return r;
}

// ---- self-test of the user client, run inside the kernel -----------------------------------------------------------------------
// A client object of the kernel's own task takes the calls an application would make; pointers inside structures are kernel
// addresses, which IOMemoryDescriptor::withAddressRange reads in the kernel task.
void AnathemaXe::userClientSelfTest() {
    note("anathema-xe-uctest-stage", "starting");
    AnathemaXeUserClient *uc = OSTypeAlloc(AnathemaXeUserClient);
    if (!uc || !uc->initWithTask(kernel_task, nullptr, AGPU_CLIENT_TYPE)) { note("anathema-xe-uctest", "FAILED: could not create the client"); return; }
    uc->dev = this;
    int step = 0;
    IOReturn rc = kIOReturnSuccess;
    uint64_t out[2] = {0, 0};
    uint64_t in[2] = {0, 0};
    IOExternalMethodArguments a;
    uint64_t features = 0;
    uint32_t hCode = 0, hData = 0, hData2 = 0, chan = 0, sync = 0, okJobs = 0;
    uint8_t *vaCode = nullptr, *vaData = nullptr, *vaData2 = nullptr;
#define XPREP() do { bzero(&a, sizeof a); a.version = 2; step++;} while (0)
#define XCALL(sel) do { rc = uc->call((sel), &a); if (rc) goto fail; } while (0)

    XPREP(); a.scalarInput = in; a.scalarInputCount = 1; a.scalarOutput = out; a.scalarOutputCount = 1; in[0] = AGPU_PARAM_ABI_VERSION;
    XCALL(AGPU_GETPARAM);
    if (out[0] != kXeAbi) { rc = 1; goto fail; }
    XPREP(); a.scalarInput = in; a.scalarInputCount = 1; a.scalarOutput = out; a.scalarOutputCount = 1; in[0] = AGPU_PARAM_FEATURES;
    XCALL(AGPU_GETPARAM);
    features = out[0];
    {
        struct agpu_device_info info;
        XPREP(); a.structureOutput = &info; a.structureOutputSize = sizeof info; XCALL(AGPU_DEVICE_INFO);
        note("anathema-xe-uctest-info", "%s chip %s device %04x features %llx", info.name, info.chip, info.device_id, features);
    }
    {
        struct agpu_bo_new bn;
        bzero(&bn, sizeof bn); bn.info.domain = AGPU_BO_DOMAIN_GART; bn.info.size = 4096;
        XPREP(); a.structureInput = &bn; a.structureInputSize = sizeof bn; a.structureOutput = &bn; a.structureOutputSize = sizeof bn;
        rc = uc->call(AGPU_BO_NEW, &a);
        if (rc != kIOReturnNotReady) { rc = 2; goto fail; }                        // BO_NEW before VM_INIT must be refused
        rc = 0;
    }
    {
        struct agpu_vm_init vi = {0x7fffc0000000ull, 0x40000000ull};
        XPREP(); a.structureInput = &vi; a.structureInputSize = sizeof vi; XCALL(AGPU_VM_INIT);
    }
    {
        struct agpu_bo_new bn;
        for (int k = 0; k < 3; k++) {
            bzero(&bn, sizeof bn); bn.info.domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE; bn.info.size = 4096;
            XPREP(); a.structureInput = &bn; a.structureInputSize = sizeof bn; a.structureOutput = &bn; a.structureOutputSize = sizeof bn;
            XCALL(AGPU_BO_NEW);
            if (k == 0) hCode = bn.info.handle; else if (k == 1) hData = bn.info.handle; else hData2 = bn.info.handle;
        }
        vaCode = uc->bos[hCode - 1].mem->va; vaData = uc->bos[hData - 1].mem->va; vaData2 = uc->bos[hData2 - 1].mem->va;
    }
    {   // bind: code at 0x10000, data at 0x20000
        struct agpu_vm_bind_op ops[2];
        bzero(ops, sizeof ops);
        ops[0].op = AGPU_VM_BIND_OP_MAP; ops[0].handle = hCode; ops[0].addr = 0x10000; ops[0].range = 4096;
        ops[1].op = AGPU_VM_BIND_OP_MAP; ops[1].handle = hData; ops[1].addr = 0x20000; ops[1].range = 4096;
        struct agpu_vm_bind vb; bzero(&vb, sizeof vb); vb.op_count = 2; vb.op_ptr = (uint64_t)(uintptr_t)ops;
        XPREP(); a.structureInput = &vb; a.structureInputSize = sizeof vb; XCALL(AGPU_VM_BIND);
    }
    {
        struct agpu_channel_alloc ca;
        bzero(&ca, sizeof ca); ca.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_GR;
        XPREP(); a.structureInput = &ca; a.structureInputSize = sizeof ca; a.structureOutput = &ca; a.structureOutputSize = sizeof ca;
        rc = uc->call(AGPU_CHANNEL_ALLOC, &a);
        if (renderOn) {                                                             // enabled: the render channel is made, then freed
            if (rc) goto fail;
            XPREP(); a.scalarInput = in; a.scalarInputCount = 1; in[0] = (uint32_t)ca.channel; XCALL(AGPU_CHANNEL_FREE);
        } else if (rc != kIOReturnUnsupported) { rc = 3; goto fail; }              // otherwise it is refused honestly
        rc = 0;
        ca.tt_ctxdma_handle = AGPU_ENGINE_RUNLIST_CE;
        XPREP(); a.structureInput = &ca; a.structureInputSize = sizeof ca; a.structureOutput = &ca; a.structureOutputSize = sizeof ca;
        XCALL(AGPU_CHANNEL_ALLOC);
        chan = (uint32_t)ca.channel;
    }
    XPREP(); a.scalarInput = in; a.scalarInputCount = 1; a.scalarOutput = out; a.scalarOutputCount = 1; in[0] = 0;
    XCALL(AGPU_SYNC_CREATE);
    sync = (uint32_t)out[0];
    // 60 jobs: each stores its number to the data page; every one signals the sync (timeline value = job number) and is waited for
    for (uint32_t r = 1; r <= 60; r++) {
        uint32_t *c = (uint32_t *)vaCode, b = 0;
        c[b++] = (0x20u << 23) | 2; c[b++] = 0x20000; c[b++] = 0; c[b++] = r;
        c[b++] = (0x0au << 23);
        __sync_synchronize();
        struct agpu_exec_push push = {0x10000, 20, 0};
        struct agpu_sync sg = {AGPU_SYNC_TIMELINE, sync, r};
        struct agpu_exec ex; bzero(&ex, sizeof ex);
        ex.channel = chan; ex.push_count = 1; ex.sig_count = 1; ex.push_ptr = (uint64_t)(uintptr_t)&push; ex.sig_ptr = (uint64_t)(uintptr_t)&sg;
        XPREP(); a.structureInput = &ex; a.structureInputSize = sizeof ex; XCALL(AGPU_EXEC);
        uint8_t wbuf[sizeof(struct agpu_sync_wait) + sizeof(struct agpu_sync_point)];
        struct agpu_sync_wait sw = {5000000000ull, AGPU_SYNC_WAIT_ALL, 1};
        struct agpu_sync_point sp = {sync, 0, r};
        memcpy(wbuf, &sw, sizeof sw); memcpy(wbuf + sizeof sw, &sp, sizeof sp);
        XPREP(); a.structureInput = wbuf; a.structureInputSize = sizeof wbuf; a.scalarOutput = out; a.scalarOutputCount = 1; XCALL(AGPU_SYNC_WAIT);
        if (*(volatile uint32_t *)vaData != r) { rc = 4; goto fail; }
        okJobs++;
    }
    {   // rebinding: point address 0x20000 at the other data buffer and run a job that must land THERE (the TLB flush works)
        struct agpu_vm_bind_op ops[2];
        bzero(ops, sizeof ops);
        ops[0].op = AGPU_VM_BIND_OP_UNMAP; ops[0].addr = 0x20000; ops[0].range = 4096;
        ops[1].op = AGPU_VM_BIND_OP_MAP; ops[1].handle = hData2; ops[1].addr = 0x20000; ops[1].range = 4096;
        struct agpu_vm_bind vb; bzero(&vb, sizeof vb); vb.op_count = 2; vb.op_ptr = (uint64_t)(uintptr_t)ops;
        XPREP(); a.structureInput = &vb; a.structureInputSize = sizeof vb; XCALL(AGPU_VM_BIND);
    }
    {
        uint32_t *c = (uint32_t *)vaCode, b = 0;
        c[b++] = (0x20u << 23) | 2; c[b++] = 0x20000; c[b++] = 0; c[b++] = 0xabcd1234;
        c[b++] = (0x0au << 23);
        __sync_synchronize();
        struct agpu_exec_push push = {0x10000, 20, 0};
        struct agpu_sync sg = {AGPU_SYNC_TIMELINE, sync, 100};
        struct agpu_exec ex; bzero(&ex, sizeof ex);
        ex.channel = chan; ex.push_count = 1; ex.sig_count = 1; ex.push_ptr = (uint64_t)(uintptr_t)&push; ex.sig_ptr = (uint64_t)(uintptr_t)&sg;
        XPREP(); a.structureInput = &ex; a.structureInputSize = sizeof ex; XCALL(AGPU_EXEC);
        if (!syncWait(sync - 1, 100, 2000000)) { rc = 5; goto fail; }
        if (*(volatile uint32_t *)vaData2 != 0xabcd1234 || *(volatile uint32_t *)vaData != 60) { rc = 6; goto fail; }
    }
    {   // query, free the channel, close
        uint32_t h = sync;
        uint64_t v[1];
        XPREP(); a.structureInput = &h; a.structureInputSize = sizeof h; a.structureOutput = v; a.structureOutputSize = sizeof v; XCALL(AGPU_SYNC_QUERY);
        if (v[0] != 100) { rc = 7; goto fail; }
    }
    XPREP(); a.scalarInput = in; a.scalarInputCount = 1; in[0] = chan; XCALL(AGPU_CHANNEL_FREE);
    uc->clientClose();
    note("anathema-xe-uctest", "PASSED: %u jobs through the user client, rebinding checked, %d steps", okJobs, step);
    return;
fail:
    note("anathema-xe-uctest", "FAILED at step %d: rc 0x%x (jobs ok %u)", step, rc, okJobs);
    // the context may still be loaded: nothing is freed
}
