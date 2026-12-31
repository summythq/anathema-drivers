// The P1 GOP console lies outside the iGPU BARs. IOBootNDRV looks for
// it in the display provider's device memory, which can be on a child nub.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include "range.h"

class AnathemaFBMem : public IOService {
    OSDeclareDefaultStructors(AnathemaFBMem)
public:
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(AnathemaFBMem, IOService)

static uint32_t pciID(IORegistryEntry *entry, const char *key) {
    OSData *data = OSDynamicCast(OSData, entry->getProperty(key));
    if (!data || data->getLength() < 2) return 0;
    const uint8_t *bytes = (const uint8_t *)data->getBytesNoCopy();
    return bytes[0] | (uint32_t)bytes[1] << 8;
}

bool AnathemaFBMem::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    IORegistryEntry *gpu = provider;
    if (!pciID(gpu, "vendor-id")) gpu = gpu->getParentEntry(gIOServicePlane);
    if (!gpu) return false;

    PE_Video video = {};
    if (!getPlatform() || getPlatform()->getConsoleInfo(&video) != kIOReturnSuccess) return false;
    const uint64_t length = p1ConsoleLength(pciID(gpu, "vendor-id"), pciID(gpu, "device-id"),
        video.v_baseAddr, video.v_width, video.v_height, video.v_rowBytes, video.v_depth,
        video.v_offset, video.v_length);
    if (!length) return false;
    const uint64_t base = video.v_baseAddr & ~1ULL;
    for (unsigned i = 0; i < provider->getDeviceMemoryCount(); i++) {
        IODeviceMemory *mem = provider->getDeviceMemoryWithIndex(i);
        if (!mem || mem->getPhysicalAddress() > base || mem->getLength() < length) continue;
        if (base - mem->getPhysicalAddress() <= mem->getLength() - length) return false;
    }
    OSArray *old = provider->getDeviceMemory();
    OSArray *ranges = old ? OSArray::withArray(old) : OSArray::withCapacity(1);
    if (!ranges) return false;
    IODeviceMemory *mem = IODeviceMemory::withRange(base, length);
    bool added = mem && ranges->setObject(mem);
    if (mem) mem->release();
    if (added) provider->setDeviceMemory(ranges);
    ranges->release();
    if (!added) return false;
    setProperty("AnathemaFBMem bytes", length, 64);
    IOLog("AnathemaFBMem: added %llu bytes of console memory to %s\n", length, provider->getName());
    return true;
}
