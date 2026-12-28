// VMwareSVGAFB: a display-only IOFramebuffer for the VMware SVGA II virtual card (PCI 15ad:0405).
//
// It drives the card in "register mode" (the mode the EFI firmware leaves it in): the resolution is set by
// writing SVGA_REG_WIDTH/HEIGHT/BITS_PER_PIXEL through the card's I/O ports, and the host shows the
// framebuffer in BAR1 without any FIFO commands. No acceleration, no hardware cursor.
//
// Register interface: VMware SVGA Device Developer Kit (svga_reg.h) and the Linux vmwgfx driver.

#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <libkern/version.h>

#define LOG(fmt, ...) IOLog("VMwareSVGAFB: " fmt "\n", ##__VA_ARGS__)

namespace svga {
enum : UInt16 { INDEX_PORT = 0, VALUE_PORT = 1 };
enum : UInt32 { ID_2 = 0x90000002 };
enum : UInt32 {
    REG_ID = 0, REG_ENABLE = 1, REG_WIDTH = 2, REG_HEIGHT = 3, REG_MAX_WIDTH = 4, REG_MAX_HEIGHT = 5,
    REG_DEPTH = 6, REG_BITS_PER_PIXEL = 7, REG_BYTES_PER_LINE = 12, REG_FB_START = 13, REG_FB_OFFSET = 14,
    REG_VRAM_SIZE = 15, REG_FB_SIZE = 16, REG_CAPABILITIES = 17, REG_CONFIG_DONE = 20, REG_PITCHLOCK = 32,
};
enum : UInt32 { CAP_PITCHLOCK = 0x00020000 };
}

struct Mode { UInt32 w, h; };

// Candidate modes; only those within the card's max size and VRAM are offered.
static const Mode kCandidates[] = {
    {1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 1024}, {1366, 768}, {1440, 900},
    {1600, 900}, {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {2048, 1152}, {2560, 1080},
    {2560, 1440}, {2560, 1600}, {3008, 1692}, {3200, 1800}, {3440, 1440}, {3840, 2160}, {3840, 2400},
    {5120, 2880},
};
static const UInt32 kMaxModes = 32;
// The size VMware asks for when the window changes (View > Autofit Guest) is kept in one of two slots. A new size goes
// into the slot macOS isn't showing, so the mode on screen stays valid until macOS switches, and the ID changes with
// every size so macOS never reuses cached details of the previous one.
static const IODisplayModeID kWindowModeBase = 0x1000;   // slots 0x1000 and 0x1001
static const char kPixelFormats[] = IO32BitDirectPixels "\0";

class VMwareSVGAFB : public IOFramebuffer {
    OSDeclareDefaultStructors(VMwareSVGAFB)

    IOPCIDevice    *pci = nullptr;
    IOMemoryMap    *ioMap = nullptr;   // BAR0, I/O ports
    IODeviceMemory *vram = nullptr;    // BAR1, framebuffer memory (retained)
    UInt32 caps = 0, maxW = 0, maxH = 0, vramSize = 0, fbSize = 0;

    Mode   modes[kMaxModes];
    UInt32 modeCount = 0;
    IODisplayModeID current = 0;       // 1-based index into modes, or the window mode's ID
    Mode   windowSlot[2] = {{0, 0}, {0, 0}};   // set by VMware Tools through the VMwareGfx service; 0x0 = empty
    int    windowLatest = -1;                  // slot holding the newest size, -1 = none yet
    IOFBInterruptProc connectProc = nullptr;   // IOGraphics' "resense the display" callback
    OSObject *connectTarget = nullptr;
    void *connectRef = nullptr;
    bool connectEnabled = false;
    IOService *gfxNub = nullptr;

    UInt32 rd(UInt32 reg) {
        pci->ioWrite32(svga::INDEX_PORT, reg, ioMap);
        return pci->ioRead32(svga::VALUE_PORT, ioMap);
    }
    void wr(UInt32 reg, UInt32 val) {
        pci->ioWrite32(svga::INDEX_PORT, reg, ioMap);
        pci->ioWrite32(svga::VALUE_PORT, val, ioMap);
    }
    const Mode *modeFor(IODisplayModeID id) const {
        if (id == kWindowModeBase || id == kWindowModeBase + 1) {
            const Mode &m = windowSlot[id - kWindowModeBase];
            return m.w ? &m : nullptr;
        }
        return (id >= 1 && (UInt32)id <= modeCount) ? &modes[id - 1] : nullptr;
    }
    bool fits(UInt32 w, UInt32 h) const {
        return w >= 640 && h >= 480 && w <= maxW && h <= maxH && (UInt64)w * h * 4 <= fbSize;
    }
    static UInt32 pitchFor(const Mode &m) { return m.w * 4; }
    void addMode(UInt32 w, UInt32 h);

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void free() override;

    IOReturn enableController() override;
    bool isConsoleDevice() override { return true; }
    IODeviceMemory *getVRAMRange() override;
    IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;

    const char *getPixelFormats() override { return kPixelFormats; }
    IOItemCount getDisplayModeCount() override { return windowLatest >= 0 ? 1 : modeCount; }
    IOReturn getDisplayModes(IODisplayModeID *all) override;
    IOReturn getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *info) override;
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
    IOReturn getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture ap, IOPixelInformation *pi) override;
    IOReturn getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth) override;
    IOReturn setDisplayMode(IODisplayModeID id, IOIndex depth) override;
    IOReturn getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth) override;
    IOReturn setStartupDisplayMode(IODisplayModeID, IOIndex) override { return kIOReturnSuccess; }
    IOReturn getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *info) override;

    IOItemCount getConnectionCount() override { return 1; }
    IOReturn getAttributeForConnection(IOIndex c, IOSelect attr, uintptr_t *value) override;
    IOReturn setAttributeForConnection(IOIndex c, IOSelect attr, uintptr_t value) override;

    IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref,
                                      void **interruptRef) override;
    IOReturn unregisterInterrupt(void *interruptRef) override;
    IOReturn setInterruptState(void *interruptRef, UInt32 state) override;

    IOReturn requestWindowSize(UInt32 w, UInt32 h);   // from VMwareGfxUserClient
};

// VMware Tools' resolutionSet plugin looks for a service of this class name and calls it when VMware asks the guest
// to fit its window: selector 1 asks whether it can, selector 0 passes {1, width, height}. These two classes answer
// exactly those calls, for root only, and do nothing else.
class VMwareGfx : public IOService {
    OSDeclareDefaultStructors(VMwareGfx)
public:
    VMwareSVGAFB *fb = nullptr;
    IOReturn newUserClient(task_t task, void *securityID, UInt32 type, OSDictionary *props, IOUserClient **handler) override;
    IOReturn newUserClient(task_t task, void *securityID, UInt32 type, IOUserClient **handler) override {
        return newUserClient(task, securityID, type, nullptr, handler);
    }
};
OSDefineMetaClassAndStructors(VMwareGfx, IOService)

class VMwareGfxUserClient : public IOUserClient {
    OSDeclareDefaultStructors(VMwareGfxUserClient)
public:
    VMwareGfx *owner = nullptr;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
};
OSDefineMetaClassAndStructors(VMwareGfxUserClient, IOUserClient)

IOReturn VMwareGfx::newUserClient(task_t task, void *securityID, UInt32 type, OSDictionary *, IOUserClient **handler) {
    if (!handler) return kIOReturnBadArgument;
    if (type != 0) return kIOReturnUnsupported;
    if (IOUserClient::clientHasPrivilege(task, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) return kIOReturnNotPrivileged;
    VMwareGfxUserClient *uc = new VMwareGfxUserClient;
    if (!uc || !uc->initWithTask(task, securityID, type) || !uc->attach(this) || !uc->start(this)) {
        if (uc) { uc->detach(this); uc->release(); }
        return kIOReturnNoResources;
    }
    uc->owner = this;
    *handler = uc;
    return kIOReturnSuccess;
}

IOReturn VMwareGfxUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                             IOExternalMethodDispatch *, OSObject *, void *) {
    if (!owner || !owner->fb || !args) return kIOReturnNotReady;
    if (selector == 1) return kIOReturnSuccess;   // "can you set the resolution?"
    if (selector != 0) return kIOReturnUnsupported;
    if (args->structureInputSize != 12 || !args->structureInput) return kIOReturnBadArgument;
    UInt32 in[3]; memcpy(in, args->structureInput, sizeof in);
    IOReturn r = owner->fb->requestWindowSize(in[1], in[2]);
    if (args->structureOutput && args->structureOutputSize >= sizeof in) {
        memcpy(args->structureOutput, in, sizeof in);
        args->structureOutputSize = sizeof in;
    }
    return r;
}

OSDefineMetaClassAndStructors(VMwareSVGAFB, IOFramebuffer)

void VMwareSVGAFB::addMode(UInt32 w, UInt32 h) {
    if (!w || !h || w > maxW || h > maxH || (UInt64)w * h * 4 > fbSize || modeCount >= kMaxModes) return;
    for (UInt32 i = 0; i < modeCount; i++)
        if (modes[i].w == w && modes[i].h == h) return;
    // keep the list sorted by area so System Settings shows it in order
    UInt32 i = modeCount++;
    while (i > 0 && (UInt64)modes[i - 1].w * modes[i - 1].h > (UInt64)w * h) { modes[i] = modes[i - 1]; i--; }
    modes[i] = {w, h};
}

IOService *VMwareSVGAFB::probe(IOService *provider, SInt32 *score) {
    IOPCIDevice *dev = OSDynamicCast(IOPCIDevice, provider);
    if (!dev) return nullptr;
    UInt32 id = dev->configRead32(kIOPCIConfigVendorID);
    if (id != 0x040515ad) return nullptr;
    LOG("probe %04x:%04x", id & 0xffff, id >> 16);
    return IOFramebuffer::probe(provider, score);
}

bool VMwareSVGAFB::start(IOService *provider) {
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->setIOEnable(true);
    pci->setMemoryEnable(true);

    ioMap = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    vram = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
    if (!ioMap || !vram) { LOG("missing BAR0 (%p) or BAR1 (%p)", ioMap, vram); return false; }
    vram->retain();

    wr(svga::REG_ID, svga::ID_2);
    UInt32 id = rd(svga::REG_ID);
    if (id != svga::ID_2) { LOG("device refused SVGA_ID_2 (reads 0x%x)", id); return false; }

    caps     = rd(svga::REG_CAPABILITIES);
    maxW     = rd(svga::REG_MAX_WIDTH);
    maxH     = rd(svga::REG_MAX_HEIGHT);
    vramSize = rd(svga::REG_VRAM_SIZE);
    fbSize   = rd(svga::REG_FB_SIZE);
    if (fbSize < vramSize) fbSize = vramSize;   // FB_SIZE reports the current mode's size; VRAM is the limit
    if ((UInt64)fbSize > vram->getLength()) fbSize = (UInt32)vram->getLength();

    UInt32 curW = rd(svga::REG_WIDTH), curH = rd(svga::REG_HEIGHT);
    LOG("caps 0x%x, max %ux%u, vram %u MiB, BAR1 0x%llx (+%u), current %ux%u %u bpp, pitch %u, config_done %u",
        caps, maxW, maxH, vramSize >> 20, (unsigned long long)vram->getPhysicalAddress(),
        rd(svga::REG_FB_OFFSET), curW, curH, rd(svga::REG_BITS_PER_PIXEL), rd(svga::REG_BYTES_PER_LINE),
        rd(svga::REG_CONFIG_DONE));

    for (const Mode &m : kCandidates) addMode(m.w, m.h);
    addMode(curW, curH);
    for (UInt32 i = 0; i < modeCount; i++)
        if (modes[i].w == curW && modes[i].h == curH) current = i + 1;
    if (!modeCount || !current) { LOG("no usable modes"); return false; }
    LOG("%u modes, current mode %d", modeCount, current);

    if (!IOFramebuffer::start(provider)) { LOG("IOFramebuffer::start failed"); return false; }

    VMwareGfx *nub = new VMwareGfx;
    if (nub && nub->init() && nub->attach(this)) {
        nub->fb = this; nub->registerService(); gfxNub = nub;
        LOG("window-fit service published for VMware Tools");
    } else {
        if (nub) nub->release();
        LOG("window-fit service not available");
    }
    return true;
}

IOReturn VMwareSVGAFB::requestWindowSize(UInt32 w, UInt32 h) {
    w &= ~7u;   // keep the pitch a multiple of 32 bytes
    if (!fits(w, h)) { LOG("window size %ux%u refused (max %ux%u, %u bytes of VRAM)", w, h, maxW, maxH, fbSize); return kIOReturnBadArgument; }
    IOWorkLoop *wl = getWorkLoop();
    if (!wl) return kIOReturnNotReady;
    return wl->runAction([](OSObject *o, void *a0, void *a1, void *, void *) -> IOReturn {
        VMwareSVGAFB *fb = (VMwareSVGAFB *)o;
        UInt32 w = (UInt32)(uintptr_t)a0, h = (UInt32)(uintptr_t)a1;
        if (fb->windowLatest >= 0 && fb->windowSlot[fb->windowLatest].w == w && fb->windowSlot[fb->windowLatest].h == h)
            return kIOReturnSuccess;
        int slot = (fb->current == kWindowModeBase) ? 1 : 0;   // never overwrite the mode on screen
        fb->windowSlot[slot] = {w, h};
        fb->windowLatest = slot;
        LOG("window size %ux%u -> mode 0x%x; resense %s", w, h, kWindowModeBase + slot,
            fb->connectProc ? (fb->connectEnabled ? "requested" : "registered but disabled") : "not registered");
        if (fb->connectProc && fb->connectEnabled) fb->connectProc(fb->connectTarget, fb->connectRef);
        return kIOReturnSuccess;
    }, this, (void *)(uintptr_t)w, (void *)(uintptr_t)h);
}

IOReturn VMwareSVGAFB::registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref,
                                                void **interruptRef) {
    if (type != kIOFBConnectInterruptType) return IOFramebuffer::registerForInterruptType(type, proc, target, ref, interruptRef);
    if (!proc || !interruptRef) return kIOReturnBadArgument;
    connectProc = proc; connectTarget = target; connectRef = ref; connectEnabled = true;
    *interruptRef = (void *)&connectProc;
    LOG("display resense callback registered");
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::unregisterInterrupt(void *interruptRef) {
    if (interruptRef != (void *)&connectProc) return IOFramebuffer::unregisterInterrupt(interruptRef);
    connectProc = nullptr; connectTarget = nullptr; connectRef = nullptr; connectEnabled = false;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::setInterruptState(void *interruptRef, UInt32 state) {
    if (interruptRef != (void *)&connectProc) return IOFramebuffer::setInterruptState(interruptRef, state);
    connectEnabled = state != 0;
    return kIOReturnSuccess;
}

void VMwareSVGAFB::free() {
    if (gfxNub) { gfxNub->release(); gfxNub = nullptr; }
    if (ioMap) { ioMap->release(); ioMap = nullptr; }
    if (vram) { vram->release(); vram = nullptr; }
    IOFramebuffer::free();
}

IOReturn VMwareSVGAFB::enableController() { return kIOReturnSuccess; }

IODeviceMemory *VMwareSVGAFB::getVRAMRange() {
    return IODeviceMemory::withSubRange(vram, 0, fbSize);
}

IODeviceMemory *VMwareSVGAFB::getApertureRange(IOPixelAperture aperture) {
    const Mode *m = modeFor(current);
    if (aperture != kIOFBSystemAperture || !m) return nullptr;
    UInt32 off = rd(svga::REG_FB_OFFSET);
    UInt32 len = round_page(rd(svga::REG_BYTES_PER_LINE) * m->h);
    if ((UInt64)off + len > vram->getLength()) return nullptr;
    return IODeviceMemory::withSubRange(vram, off, len);
}

IOReturn VMwareSVGAFB::getDisplayModes(IODisplayModeID *all) {
    // Once VMware has sent a window size, that size is the only mode offered. macOS reapplies a saved resolution
    // whenever it is still listed, so listing the others would keep the old size on screen.
    if (windowLatest >= 0) { all[0] = kWindowModeBase + windowLatest; return kIOReturnSuccess; }
    for (UInt32 i = 0; i < modeCount; i++) all[i] = i + 1;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::getInformationForDisplayMode(IODisplayModeID id, IODisplayModeInformation *info) {
    const Mode *m = modeFor(id);
    if (!m || !info) return kIOReturnBadArgument;
    bzero(info, sizeof(*info));
    info->nominalWidth  = m->w;
    info->nominalHeight = m->h;
    info->refreshRate   = 60 << 16;
    info->maxDepthIndex = 0;
    info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag;
    // The window size, once VMware has sent one, is the display's preferred mode; before that, the current one.
    if (windowLatest >= 0 ? id == kWindowModeBase + windowLatest : id == current) info->flags |= kDisplayModeDefaultFlag;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::getPixelInformation(IODisplayModeID id, IOIndex depth, IOPixelAperture ap,
                                           IOPixelInformation *pi) {
    const Mode *m = modeFor(id);
    if (!m || !pi || depth != 0 || ap != kIOFBSystemAperture) return kIOReturnBadArgument;
    bzero(pi, sizeof(*pi));
    pi->bytesPerRow      = (id == current) ? rd(svga::REG_BYTES_PER_LINE) : pitchFor(*m);
    pi->bitsPerPixel     = 32;
    pi->pixelType        = kIORGBDirectPixels;
    pi->componentCount   = 3;
    pi->bitsPerComponent = 8;
    pi->componentMasks[0] = 0x00ff0000;
    pi->componentMasks[1] = 0x0000ff00;
    pi->componentMasks[2] = 0x000000ff;
    strlcpy(pi->pixelFormat, IO32BitDirectPixels, sizeof(pi->pixelFormat));
    pi->activeWidth  = m->w;
    pi->activeHeight = m->h;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::getCurrentDisplayMode(IODisplayModeID *id, IOIndex *depth) {
    if (id) *id = current;
    if (depth) *depth = 0;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::getStartupDisplayMode(IODisplayModeID *id, IOIndex *depth) {
    return getCurrentDisplayMode(id, depth);
}

IOReturn VMwareSVGAFB::setDisplayMode(IODisplayModeID id, IOIndex depth) {
    const Mode *m = modeFor(id);
    if (!m || depth != 0) return kIOReturnBadArgument;
    if (caps & svga::CAP_PITCHLOCK) wr(svga::REG_PITCHLOCK, pitchFor(*m));
    wr(svga::REG_WIDTH, m->w);
    wr(svga::REG_HEIGHT, m->h);
    wr(svga::REG_BITS_PER_PIXEL, 32);
    wr(svga::REG_ENABLE, 1);
    UInt32 w = rd(svga::REG_WIDTH), h = rd(svga::REG_HEIGHT);
    LOG("mode %d: asked %ux%u, card now %ux%u pitch %u offset %u", id, m->w, m->h, w, h,
        rd(svga::REG_BYTES_PER_LINE), rd(svga::REG_FB_OFFSET));
    if (w != m->w || h != m->h) return kIOReturnUnsupportedMode;
    current = id;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::getTimingInfoForDisplayMode(IODisplayModeID id, IOTimingInformation *info) {
    const Mode *m = modeFor(id);
    if (!m || !info) return kIOReturnBadArgument;
    bzero(info, sizeof(*info));
    info->appleTimingID = kIOTimingIDApple_FixedRateLCD;
    info->flags = kIODetailedTimingValid;
    IODetailedTimingInformationV2 &t = info->detailedInfo.v2;
    t.horizontalActive   = m->w;
    t.verticalActive     = m->h;
    t.horizontalBlanking = 160;
    t.verticalBlanking   = 30;
    t.horizontalSyncOffset = 48;
    t.horizontalSyncPulseWidth = 32;
    t.verticalSyncOffset = 3;
    t.verticalSyncPulseWidth = 5;
    t.pixelClock    = (UInt64)(m->w + 160) * (m->h + 30) * 60;
    t.minPixelClock = t.pixelClock;
    t.maxPixelClock = t.pixelClock;
    return kIOReturnSuccess;
}

IOReturn VMwareSVGAFB::getAttributeForConnection(IOIndex c, IOSelect attr, uintptr_t *value) {
    if (c != 0) return kIOReturnBadArgument;
    switch (attr) {
    case kConnectionEnable:
    case kConnectionCheckEnable:
        if (value) *value = 1;
        return kIOReturnSuccess;
    case kConnectionFlags:
        if (value) *value = 0;
        return kIOReturnSuccess;
    case kConnectionChanged:
        return kIOReturnSuccess;
    case kConnectionSupportsHLDDCSense:
    case kConnectionSupportsAppleSense:
    case kConnectionSupportsLLDDCSense:
        return kIOReturnUnsupported;
    default:
        return IOFramebuffer::getAttributeForConnection(c, attr, value);
    }
}

IOReturn VMwareSVGAFB::setAttributeForConnection(IOIndex c, IOSelect attr, uintptr_t value) {
    if (c != 0) return kIOReturnBadArgument;
    switch (attr) {
    case kConnectionProbe:
    case kConnectionPower:
        return kIOReturnSuccess;
    default:
        return IOFramebuffer::setAttributeForConnection(c, attr, value);
    }
}

// --- kmod glue (what libkmod would provide); C++ constructors are run by the kernel's OSKext loader.
extern "C" {
#include <mach/kmod.h>
kern_return_t vmsvgafb_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t vmsvgafb_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(io.github.mikedunkin.VMwareSVGAFB, "1.2.1", vmsvgafb_start, vmsvgafb_stop)
__private_extern__ kmod_start_func_t *_realmain = vmsvgafb_start;
__private_extern__ kmod_stop_func_t *_antimain = vmsvgafb_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
}
