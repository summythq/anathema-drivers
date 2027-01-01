/* AnathemaURE: Realtek RTL8153 USB 3.0 gigabit Ethernet, derived from OpenBSD's ure(4) (sys/dev/usb/if_ure.c and
 * if_urereg.h), for IOKit.
 *
 * Copyright (c) 2015, 2016, 2019 Kevin Lo <kevlo@openbsd.org>
 * Copyright (c) 2020 Jonathon Fletcher <jonathon.fletcher@gmail.com>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/* The adapter (0bda:8153) has two configurations: a CDC one, which Apple's drivers run, and the vendor's, which this one
 * does. It keeps out of the way unless the boot argument anxure=1 asks for it: see AnathemaURESelect.
 *
 * Structure is copied from AnathemaAXEN, Anathema's first USB network driver; see its long comment for the IOKit +
 * IOUSBHost pattern (interface open, copyPipe per endpoint, synchronous vendor requests from the work loop only,
 * asynchronous bulk transfers whose completions re-arm themselves, enabled-flag teardown). What differs for ure:
 *  - Register access is Realtek's: every read and write is a 4-byte window in one of two address spaces (PLA or
 *    USB), named by wIndex, with a byte-enable mask folded into wIndex on writes. bRequest is always 0x05.
 *  - The PHY lives behind the "OCP" indirection (PLA_OCP_GPHY_BASE), reached by ocpRead/ocpWrite.
 *  - No interrupt endpoint: link is polled once a second from PLA_PHYSTATUS.
 *  - The receive buffer aggregates frames behind 24-byte headers, 8-byte aligned; transmit prefixes each frame
 *    with an 8-byte header. Every receive offset is bounds-checked against the transfer, as in AXEN.
 *  - Only the plain RTL8153 (chip version 0x5c00..0x5c30) is handled; it needs no firmware upload. The 8152 /
 *    8153B / 8156 / 8157 / 8159 variants are not ported.
 * No jumbo frames, no VLAN hardware tagging, no wake-on-LAN. Transmit checksums are left to the stack; the chip's
 * receive checksum results are reported.
 *
 * When the adapter goes away:
 *  - Unplugged, with or without traffic: requests and transfers fail, the USB family terminates the interface, and
 *    willTerminate() stops the queue and takes every transfer back before stop() lets go of anything. Each transfer under
 *    way holds the driver, so one that comes back late finds it. Plugged in again it is a new device and a new driver.
 *  - Asleep: setPowerState() stops the traffic. The port may lose its power then, and the chip everything it was told, so
 *    waking always starts from the attach-time bring-up. Where the chip does not answer yet it is tried again, less and
 *    less often, for about two minutes.
 *  - A transfer that fails halts its pipe until that is cleared, which the work loop does, at once and then once a second. */

#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
/* RootDomain.h (pulled in by IOUSBHostDevice.h) uses these without declaring them in this SDK; as in AXEN. */
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <libkern/OSByteOrder.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include "ure_hw.h"
#include "ure_power.h"
#include <IOKit/IOInterruptEventSource.h>

#define LOG(fmt, ...) IOLog("AnathemaURE: " fmt "\n", ##__VA_ARGS__)

enum {
    kNumRx = 4,                 /* bulk-in transfers kept in flight */
    kNumTx = 32,                /* bulk-out transfers, one frame each */
    kTxBufSize = 2048,
    kMaxFrame = 1518,           /* 1514 + a VLAN tag */
    kCtrlTimeoutMs = 1000,
    kTxTimeoutMs = 5000,
    kDrainMs = 1000,            /* for transfers that an abort does not bring back at once */
    kLostTicks = 3,             /* seconds without an answer after which the chip is started anew */
};

/* The vendor's configuration is taken only when asked for. Without anxure=1 neither class below matches anything, and
 * Apple's CDC drivers have the adapter, as they have without this kext. */
static bool askedFor() {
    uint32_t v = 0;
    return PE_parse_boot_argn("anxure", &v, sizeof(v)) && v == 1;
}

class AnathemaURE;

struct UsbSlot {
    AnathemaURE *owner;
    IOBufferMemoryDescriptor *md;
    uint8_t *va;
    IOUSBHostCompletion done;
    UsbSlot *next;              /* tx free list */
    volatile uint32_t armed;    /* rx: a transfer is outstanding; claimed with compare-and-swap */
};

class AnathemaURE : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaURE)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    bool willTerminate(IOService *provider, IOOptionBits options) override;

    IOReturn registerWithPolicyMaker(IOService *) override;
    IOReturn setPowerState(unsigned long, IOService *) override;
    bool createWorkLoop() override;
    IOWorkLoop *getWorkLoop() const override;
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *netif) override;

    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    UInt32 outputPacket(mbuf_t m, void *param) override;

    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

private:
    IOUSBHostInterface *intf;
    IOUSBHostPipe *pipeIn, *pipeOut;
    uint16_t outMaxPacket;
    uint32_t chipVer;
    const char *model;
    bool intfOpen;

    IOWorkLoop *workLoop;
    IOTimerEventSource *timer;
    IOInterruptEventSource *refill;
    UrePower power;
    static void serviceRx(OSObject *, IOInterruptEventSource *, int);
    static IOReturn transition(OSObject *, void *, void *, void *, void *);
    void publishPower();
    void stopQueue();
    bool quiesce();
    void restore();
    void clearHalt(IOUSBHostPipe *pipe, volatile bool &halted, bool &tried, const char *what);
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    UsbSlot rx[kNumRx], tx[kNumTx];
    UsbSlot *txFree;
    IOSimpleLock *txLock;
    volatile bool txStalled;
    volatile uint32_t inFlight;             /* transfers the pipes have: each holds the driver, see took() and gave() */
    void took() { retain(); __sync_fetch_and_add(&inFlight, 1); }
    void gave() { __sync_fetch_and_sub(&inFlight, 1); release(); }     /* perhaps the last hold: nothing of ours after it */
    volatile bool haltedIn, haltedOut;      /* a transfer failed: nothing goes through the pipe until that is cleared */
    bool triedIn, triedOut;                 /* cleared once since the last tick */
    uint32_t rxErrors, ctrlErrors, silent;  /* silent: ticks in a row without an answer */
    volatile uint32_t nRxArm, nRxDone, nRxFail, nTxDone, nTxFail;
    void publishCounters();

    IOEthernetAddress macAddr;
    uint32_t mcastHash[2];
    uint16_t advertise, advertise1000;
    volatile bool enabled;
    bool promisc, allMulti;
    bool linkUp;
    uint32_t linkSpeed;
    bool linkFull;

    /* chip access */
    IOReturn ctl(bool write, uint16_t val, uint16_t index, void *buf, uint16_t len);
    uint8_t read1(uint16_t reg, uint16_t type);
    uint16_t read2(uint16_t reg, uint16_t type);
    uint32_t read4(uint16_t reg, uint16_t type);
    void write1(uint16_t reg, uint16_t type, uint32_t val);
    void write2(uint16_t reg, uint16_t type, uint32_t val);
    void write4(uint16_t reg, uint16_t type, uint32_t val);
    void setbit1(uint16_t reg, uint16_t type, uint8_t b)  { write1(reg, type, read1(reg, type) | b); }
    void clrbit1(uint16_t reg, uint16_t type, uint8_t b)  { write1(reg, type, read1(reg, type) & ~b); }
    void setbit2(uint16_t reg, uint16_t type, uint16_t b) { write2(reg, type, read2(reg, type) | b); }
    void clrbit2(uint16_t reg, uint16_t type, uint16_t b) { write2(reg, type, read2(reg, type) & ~b); }
    void setbit4(uint16_t reg, uint16_t type, uint32_t b) { write4(reg, type, read4(reg, type) | b); }
    void clrbit4(uint16_t reg, uint16_t type, uint32_t b) { write4(reg, type, read4(reg, type) & ~b); }
    uint16_t ocpRead(uint16_t addr);
    void ocpWrite(uint16_t addr, uint16_t data);
    uint16_t miiRead(uint8_t reg)        { return ocpRead(URE_OCP_BASE_MII + reg * 2); }
    void miiWrite(uint8_t reg, uint16_t v) { ocpWrite(URE_OCP_BASE_MII + reg * 2, v); }

    bool readMac();
    bool chipPowerInit();   /* ure_rtl8153_init: attach-time power/PHY bring-up */
    bool nicReset();        /* ure_rtl8153_nic_reset: FIFO/OOB/teredo reset at enable */
    void ifmediaInit();     /* ure_ifmedia_init: program MAC, aggregation, enable TX/RX */
    void disableTeredo();
    void resetBmu();
    bool chipReset();
    void setRxFilter();     /* ure_iff */
    void setupPhy();
    bool checkLink();       /* false: the chip did not answer */
    uint16_t phyStatus(uint16_t desired);

    bool allocSlot(UsbSlot &s, size_t bytes, IOUSBHostCompletionAction action);
    void freeSlot(UsbSlot &s);
    bool armRx(UsbSlot *s);
    bool abortPipes();
    void parseRx(const uint8_t *buf, uint32_t len);

    static void rxDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void txDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    void tick(IOTimerEventSource *src);
};

OSDefineMetaClassAndStructors(AnathemaURE, IOEthernetController)
#define super IOEthernetController

/* Matches the whole device ahead of Apple's CDC drivers and answers with Apple's own driver for composite devices, which
 * picks the first configuration, the vendor's, and publishes the interface AnathemaURE matches. A personality could name
 * that driver itself (AnathemaAXEN's do), but not ask for the boot argument first. */
class AnathemaURESelect : public IOService {
    OSDeclareDefaultStructors(AnathemaURESelect)
    IOService *chosen;
public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        if (!askedFor()) { LOG("without anxure=1 the adapter stays with Apple's CDC drivers"); return NULL; }
        static const char *const name = "AppleUSBHostCompositeDevice";
        OSObject *o = OSMetaClass::allocClassWithName(name);
        chosen = OSDynamicCast(IOService, o);
        if (!chosen) { OSSafeReleaseNULL(o); LOG("no %s", name); return NULL; }
        OSDictionary *d = OSDictionary::withDictionary(getPropertyTable());
        OSString *s = OSString::withCString(name);
        if (d && s) d->setObject("IOClass", s);
        /* what IOService does with a driver it makes itself; free() lets go of it, after IOService took its own hold */
        IOService *answer = NULL;
        if (d && s && chosen->init(d) && chosen->attach(provider)) {
            answer = chosen->probe(provider, score);
            chosen->detach(provider);
        }
        OSSafeReleaseNULL(d);
        OSSafeReleaseNULL(s);
        return answer;
    }
    void free() override { OSSafeReleaseNULL(chosen); IOService::free(); }
};
OSDefineMetaClassAndStructors(AnathemaURESelect, IOService)

/* ---- chip access (ure_ctl and the register helpers) */

IOReturn AnathemaURE::ctl(bool write, uint16_t val, uint16_t index, void *buf, uint16_t len) {
    StandardUSB::DeviceRequest req;
    req.bmRequestType = (write ? kDeviceRequestDirectionOut : kDeviceRequestDirectionIn) |
                        kDeviceRequestTypeVendor | kDeviceRequestRecipientDevice;
    req.bRequest = URE_REQ_REGS;
    req.wValue = val;
    req.wIndex = index;
    req.wLength = len;
    uint32_t done = 0;
    IOReturn r = intf->deviceRequest(req, buf, done, kCtrlTimeoutMs);
    if (!write && r == kIOReturnSuccess && done != len) r = kIOReturnUnderrun;
    if (r != kIOReturnSuccess && ctrlErrors++ < 20)
        LOG("vendor request %s reg 0x%04x index 0x%04x failed: 0x%x", write ? "write" : "read", val, index, r);
    return r;
}

uint8_t AnathemaURE::read1(uint16_t reg, uint16_t type) {
    uint8_t shift = (reg & 3) << 3, temp[4] = {0};
    reg &= ~3;
    ctl(false, reg, type, temp, 4);
    return (OSReadLittleInt32(temp, 0) >> shift) & 0xff;
}
uint16_t AnathemaURE::read2(uint16_t reg, uint16_t type) {
    uint8_t shift = (reg & 2) << 3, temp[4] = {0};
    reg &= ~3;
    ctl(false, reg, type, temp, 4);
    return (OSReadLittleInt32(temp, 0) >> shift) & 0xffff;
}
uint32_t AnathemaURE::read4(uint16_t reg, uint16_t type) {
    uint8_t temp[4] = {0};
    ctl(false, reg, type, temp, 4);
    return OSReadLittleInt32(temp, 0);
}
void AnathemaURE::write1(uint16_t reg, uint16_t type, uint32_t val) {
    uint16_t byen = URE_BYTE_EN_BYTE;
    uint8_t shift = reg & 3, temp[4];
    val &= 0xff;
    if (reg & 3) { byen <<= shift; val <<= (shift << 3); reg &= ~3; }
    OSWriteLittleInt32(temp, 0, val);
    ctl(true, reg, type | byen, temp, 4);
}
void AnathemaURE::write2(uint16_t reg, uint16_t type, uint32_t val) {
    uint16_t byen = URE_BYTE_EN_WORD;
    uint8_t shift = reg & 2, temp[4];
    val &= 0xffff;
    if (reg & 2) { byen <<= shift; val <<= (shift << 3); reg &= ~3; }
    OSWriteLittleInt32(temp, 0, val);
    ctl(true, reg, type | byen, temp, 4);
}
void AnathemaURE::write4(uint16_t reg, uint16_t type, uint32_t val) {
    uint8_t temp[4];
    OSWriteLittleInt32(temp, 0, val);
    ctl(true, reg, type | URE_BYTE_EN_DWORD, temp, 4);
}

uint16_t AnathemaURE::ocpRead(uint16_t addr) {
    write2(URE_PLA_OCP_GPHY_BASE, URE_MCU_TYPE_PLA, addr & 0xf000);
    return read2((addr & 0x0fff) | 0xb000, URE_MCU_TYPE_PLA);
}
void AnathemaURE::ocpWrite(uint16_t addr, uint16_t data) {
    write2(URE_PLA_OCP_GPHY_BASE, URE_MCU_TYPE_PLA, addr & 0xf000);
    write2((addr & 0x0fff) | 0xb000, URE_MCU_TYPE_PLA, data);
}

/* ---- bring-up */

bool AnathemaURE::readMac() {
    uint8_t eaddr[8] = {0};
    if (ctl(false, URE_PLA_BACKUP, URE_MCU_TYPE_PLA, eaddr, 8) != kIOReturnSuccess) return false;
    memcpy(macAddr.bytes, eaddr, 6);
    return true;
}

uint16_t AnathemaURE::phyStatus(uint16_t desired) {
    uint16_t reg = 0;
    uint32_t before = ctrlErrors;
    for (int i = 0; i < 500; i++) {
        reg = ocpRead(URE_OCP_PHY_STATUS) & URE_PHY_STAT_MASK;
        if (ctrlErrors != before) return 0;
        if (desired) { if (reg == desired) break; }
        else if (reg == URE_PHY_STAT_LAN_ON || reg == URE_PHY_STAT_PWRDN || reg == URE_PHY_STAT_EXT_INIT) break;
        IOSleep(20);
    }
    return reg;
}

/* ure_rtl8153_init */
bool AnathemaURE::chipPowerInit() {
    uint32_t before = ctrlErrors;
    uint8_t u1u2[8];
    memset(u1u2, 0, sizeof(u1u2));
    ctl(true, URE_USB_TOLERANCE, URE_BYTE_EN_SIX_BYTES, u1u2, sizeof(u1u2));

    int i;
    for (i = 0; i < 500; i++) {
        if (ctrlErrors != before) return false;
        if (read2(URE_PLA_BOOT_CTRL, URE_MCU_TYPE_PLA) & URE_AUTOLOAD_DONE) break;
        IOSleep(20);
    }
    if (i == 500) { LOG("timeout waiting for chip autoload"); return false; }

    phyStatus(0);
    if (ctrlErrors != before) return false;
    if (chipVer & (URE_CHIP_VER_5C00 | URE_CHIP_VER_5C10 | URE_CHIP_VER_5C20))
        ocpWrite(URE_OCP_ADC_CFG, URE_CKADSEL_L | URE_ADC_EN | URE_EN_EMI_L);
    if (phyStatus(URE_PHY_STAT_LAN_ON) != URE_PHY_STAT_LAN_ON || ctrlErrors != before) return false;

    clrbit2(URE_USB_U2P3_CTRL, URE_MCU_TYPE_USB, URE_U2P3_ENABLE);

    if (chipVer & URE_CHIP_VER_5C10) {
        uint16_t reg = read2(URE_USB_SSPHYLINK1, URE_MCU_TYPE_USB);     /* SSPHYLINK2 scale: see ure(4) */
        (void)reg;
    }
    if (chipVer & (URE_CHIP_VER_5C20 | URE_CHIP_VER_5C30)) {
        if (read2(URE_USB_BURST_SIZE, URE_MCU_TYPE_USB))
            setbit1(URE_USB_CSR_DUMMY1, URE_MCU_TYPE_USB, URE_DYNAMIC_BURST);
        else
            clrbit1(URE_USB_CSR_DUMMY1, URE_MCU_TYPE_USB, URE_DYNAMIC_BURST);
    }
    setbit1(URE_USB_CSR_DUMMY2, URE_MCU_TYPE_USB, URE_EP4_FULL_FC);
    clrbit2(URE_USB_WDT11_CTRL, URE_MCU_TYPE_USB, URE_TIMER11_EN);
    clrbit2(URE_PLA_LED_FEATURE, URE_MCU_TYPE_PLA, URE_LED_MODE_MASK);

    write1(URE_USB_LPM_CTRL, URE_MCU_TYPE_USB, URE_FIFO_EMPTY_1FB | URE_ROK_EXIT_LPM | URE_LPM_TIMER_500US);

    uint16_t reg = read2(URE_USB_AFE_CTRL2, URE_MCU_TYPE_USB);
    reg &= ~URE_SEN_VAL_MASK;
    reg |= URE_SEN_VAL_NORMAL | URE_SEL_RXIDLE;
    write2(URE_USB_AFE_CTRL2, URE_MCU_TYPE_USB, reg);

    write2(URE_USB_CONNECT_TIMER, URE_MCU_TYPE_USB, 0x0001);

    clrbit2(URE_USB_POWER_CUT, URE_MCU_TYPE_USB, URE_PWR_EN | URE_PHASE2_EN);
    clrbit2(URE_USB_MISC_0, URE_MCU_TYPE_USB, URE_PCUT_STATUS);

    memset(u1u2, 0xff, sizeof(u1u2));
    ctl(true, URE_USB_TOLERANCE, URE_BYTE_EN_SIX_BYTES, u1u2, sizeof(u1u2));

    write2(URE_PLA_MAC_PWR_CTRL, URE_MCU_TYPE_PLA, 0);
    write2(URE_PLA_MAC_PWR_CTRL2, URE_MCU_TYPE_PLA, 0);
    write2(URE_PLA_MAC_PWR_CTRL3, URE_MCU_TYPE_PLA, 0);
    write2(URE_PLA_MAC_PWR_CTRL4, URE_MCU_TYPE_PLA, 0);

    clrbit2(URE_USB_USB_CTRL, URE_MCU_TYPE_USB, URE_RX_AGG_DISABLE | URE_RX_ZERO_EN);
    setbit2(URE_PLA_RSTTALLY, URE_MCU_TYPE_PLA, URE_TALLY_RESET);
    return true;
}

bool AnathemaURE::chipReset() {
    uint32_t before = ctrlErrors;
    write1(URE_PLA_CR, URE_MCU_TYPE_PLA, URE_CR_RST);
    for (int i = 0; i < URE_TIMEOUT; i++) {
        if (ctrlErrors != before) return false;
        if (!(read1(URE_PLA_CR, URE_MCU_TYPE_PLA) & URE_CR_RST)) return ctrlErrors == before;
        IODelay(100);
    }
    LOG("reset never completed");
    return false;
}

void AnathemaURE::resetBmu() {
    uint8_t reg = read1(URE_USB_BMU_RESET, URE_MCU_TYPE_USB);
    reg &= ~(URE_BMU_RESET_EP_IN | URE_BMU_RESET_EP_OUT);
    write1(URE_USB_BMU_RESET, URE_MCU_TYPE_USB, reg);
    reg |= URE_BMU_RESET_EP_IN | URE_BMU_RESET_EP_OUT;
    write1(URE_USB_BMU_RESET, URE_MCU_TYPE_USB, reg);
}

void AnathemaURE::disableTeredo() {
    clrbit2(URE_PLA_TEREDO_CFG, URE_MCU_TYPE_PLA,
            URE_TEREDO_SEL | URE_TEREDO_RS_EVENT_MASK | URE_OOB_TEREDO_EN);
    write2(URE_PLA_WDT6_CTRL, URE_MCU_TYPE_PLA, URE_WDT6_SET_MODE);
    write2(URE_PLA_REALWOW_TIMER, URE_MCU_TYPE_PLA, 0);
    write4(URE_PLA_TEREDO_TIMER, URE_MCU_TYPE_PLA, 0);
}

/* ure_rtl8153_nic_reset (plain 8153 path) */
bool AnathemaURE::nicReset() {
    uint32_t before = ctrlErrors;
    uint8_t u1u2[8];
    memset(u1u2, 0, sizeof(u1u2));
    ctl(true, URE_USB_TOLERANCE, URE_BYTE_EN_SIX_BYTES, u1u2, sizeof(u1u2));
    clrbit2(URE_USB_U2P3_CTRL, URE_MCU_TYPE_USB, URE_U2P3_ENABLE);

    /* disable ALDPS and wait for the MCU to idle */
    ocpWrite(URE_OCP_POWER_CFG, ocpRead(URE_OCP_POWER_CFG) & ~URE_EN_ALDPS);
    for (int i = 0; i < 20; i++) { IOSleep(1); if (read2(0xe000, URE_MCU_TYPE_PLA) & 0x0100) break; }

    setbit2(URE_PLA_MISC_1, URE_MCU_TYPE_PLA, URE_RXDY_GATED_EN);
    disableTeredo();
    clrbit4(URE_PLA_RCR, URE_MCU_TYPE_PLA, URE_RCR_ACPT_ALL);
    if (!chipReset()) return false;
    resetBmu();
    clrbit1(URE_PLA_OOB_CTRL, URE_MCU_TYPE_PLA, URE_NOW_IS_OOB);
    clrbit2(URE_PLA_SFF_STS_7, URE_MCU_TYPE_PLA, URE_MCU_BORW_EN);

    int i;
    for (i = 0; i < URE_TIMEOUT; i++) {
        if (ctrlErrors != before) return false;
        if (read1(URE_PLA_OOB_CTRL, URE_MCU_TYPE_PLA) & URE_LINK_LIST_READY) break;
        IOSleep(1);
    }
    if (i == URE_TIMEOUT) { LOG("timeout waiting for OOB control (1)"); return false; }
    setbit2(URE_PLA_SFF_STS_7, URE_MCU_TYPE_PLA, URE_RE_INIT_LL);
    for (i = 0; i < URE_TIMEOUT; i++) {
        if (ctrlErrors != before) return false;
        if (read1(URE_PLA_OOB_CTRL, URE_MCU_TYPE_PLA) & URE_LINK_LIST_READY) break;
        IOSleep(1);
    }
    if (i == URE_TIMEOUT) { LOG("timeout waiting for OOB control (2)"); return false; }

    /* clear RX VLAN tagging (CPCR) */
    clrbit2(URE_PLA_CPCR, URE_MCU_TYPE_PLA, URE_CPCR_RX_VLAN);

    write2(URE_PLA_RMS, URE_MCU_TYPE_PLA, kMaxFrame + ETHER_CRC_LEN);
    write1(URE_PLA_MTPS, URE_MCU_TYPE_PLA, URE_MTPS_JUMBO);

    setbit2(URE_PLA_TCR0, URE_MCU_TYPE_PLA, URE_TCR0_AUTO_FIFO);
    if (!chipReset()) return false;
    write4(URE_PLA_RXFIFO_CTRL0, URE_MCU_TYPE_PLA, URE_RXFIFO_THR1_NORMAL);
    write2(URE_PLA_RXFIFO_CTRL1, URE_MCU_TYPE_PLA, URE_RXFIFO_THR2_NORMAL);
    write2(URE_PLA_RXFIFO_CTRL2, URE_MCU_TYPE_PLA, URE_RXFIFO_THR3_NORMAL);
    write4(URE_PLA_TXFIFO_CTRL, URE_MCU_TYPE_PLA, URE_TXFIFO_THR_NORMAL2);

    /* plain-8153 LANWAKE/SSPHY tweaks (the non-8153B else branch) */
    setbit1(URE_PLA_CONFIG6, URE_MCU_TYPE_PLA, URE_LANWAKE_CLR_EN);
    clrbit1(URE_PLA_LWAKE_CTRL_REG, URE_MCU_TYPE_PLA, URE_LANWAKE_PIN);
    clrbit2(URE_USB_SSPHYLINK1, URE_MCU_TYPE_USB, 0x0002 /* DELAY_PHY_PWR_CHG */);

    /* enable ALDPS */
    ocpWrite(URE_OCP_POWER_CFG, ocpRead(URE_OCP_POWER_CFG) | URE_EN_ALDPS);

    memset(u1u2, 0xff, sizeof(u1u2));
    ctl(true, URE_USB_TOLERANCE, URE_BYTE_EN_SIX_BYTES, u1u2, sizeof(u1u2));
    return true;
}

/* ure_ifmedia_init: station address, receive aggregation, enable TX/RX */
void AnathemaURE::ifmediaInit() {
    uint8_t mac8[8] = {0};
    memcpy(mac8, macAddr.bytes, 6);
    write1(URE_PLA_CRWECR, URE_MCU_TYPE_PLA, URE_CRWECR_CONFIG);
    ctl(true, URE_PLA_IDR, URE_MCU_TYPE_PLA | URE_BYTE_EN_SIX_BYTES, mac8, 8);
    write1(URE_PLA_CRWECR, URE_MCU_TYPE_PLA, URE_CRWECR_NORMAL);

    /* receive early-size / aggregation tuning (plain-8153 else branch) */
    uint32_t reg = URE_8153_RX_BUFSZ - (kMaxFrame + ETHER_CRC_LEN) - (URE_RXHDR_LEN + URE_RX_BUF_ALIGN);
    write2(URE_USB_RX_EARLY_SIZE, URE_MCU_TYPE_USB, reg / 4);
    write2(URE_USB_RX_EARLY_AGG, URE_MCU_TYPE_USB, 85000U / 8);     /* SuperSpeed coalesce */

    /* reset the packet filter */
    clrbit2(URE_PLA_FMC, URE_MCU_TYPE_PLA, URE_FMC_FCR_MCU_EN);
    setbit2(URE_PLA_FMC, URE_MCU_TYPE_PLA, URE_FMC_FCR_MCU_EN);

    setbit1(URE_PLA_CR, URE_MCU_TYPE_PLA, URE_CR_RE | URE_CR_TE);
    clrbit2(URE_PLA_MISC_1, URE_MCU_TYPE_PLA, URE_RXDY_GATED_EN);
}

/* ure_iff */
void AnathemaURE::setRxFilter() {
    if (!power.available()) return;
    uint32_t rxmode = read4(URE_PLA_RCR, URE_MCU_TYPE_PLA);
    rxmode &= ~URE_RCR_ACPT_ALL;
    rxmode |= URE_RCR_APM | URE_RCR_AB | URE_RCR_AM;
    uint32_t hashes[2];
    if (promisc) {
        rxmode |= URE_RCR_AAP;
        hashes[0] = hashes[1] = 0xffffffff;
    } else if (allMulti) {
        hashes[0] = hashes[1] = 0xffffffff;
    } else {
        hashes[0] = mcastHash[0];
        hashes[1] = mcastHash[1];
    }
    uint32_t swapped[2] = { OSSwapInt32(hashes[1]), OSSwapInt32(hashes[0]) };
    ctl(true, URE_PLA_MAR, URE_MCU_TYPE_PLA | URE_BYTE_EN_DWORD, swapped, sizeof(swapped));
    write4(URE_PLA_RCR, URE_MCU_TYPE_PLA, rxmode);
}

/* big-endian CRC-32 of a MAC address, as the multicast hash wants it */
static uint32_t crc32Be(const uint8_t *p, int len) {
    uint32_t crc = 0xffffffff;
    for (int i = 0; i < len; i++)
        for (int b = 0; b < 8; b++) {
            uint32_t carry = ((crc >> 31) & 1) ^ ((p[i] >> b) & 1);
            crc <<= 1;
            if (carry) crc ^= 0x04c11db7;
        }
    return crc;
}

/* clause-22 autonegotiation with what selectMedium() allows */
void AnathemaURE::setupPhy() {
    miiWrite(MII_ANAR, advertise | ANAR_PAUSE | ANAR_ASM_PAUSE | ANAR_CSMA);
    miiWrite(MII_100T2CR, advertise1000);
    miiWrite(MII_BMCR, BMCR_AUTOEN | BMCR_STARTNEG);
}

bool AnathemaURE::checkLink() {
    uint32_t before = ctrlErrors;
    uint16_t sr = read2(URE_PLA_PHYSTATUS, URE_MCU_TYPE_PLA);
    if (ctrlErrors != before) return false;
    bool up = (sr & URE_PHYSTATUS_LINK) != 0;
    uint32_t speed = (sr & URE_PHYSTATUS_1000MBPS) ? 1000 : (sr & URE_PHYSTATUS_100MBPS) ? 100 : 10;
    bool full = (sr & URE_PHYSTATUS_FDX) != 0;
    if (up == linkUp && (!up || (speed == linkSpeed && full == linkFull))) return true;
    linkUp = up;
    linkSpeed = speed;
    linkFull = full;
    if (!up) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return true;
    }
    /* after a link change the MAC's TX/RX enables want re-asserting */
    setbit1(URE_PLA_CR, URE_MCU_TYPE_PLA, URE_CR_RE | URE_CR_TE);
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
                               speed == 100 ? (full ? medium100f : medium100h) : (full ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex", speed, full ? "full" : "half");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
    return true;
}

/* ---- transfers */

bool AnathemaURE::allocSlot(UsbSlot &s, size_t bytes, IOUSBHostCompletionAction action) {
    s.owner = this;
    s.md = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, bytes, 64);
    if (!s.md) return false;
    s.va = (uint8_t *)s.md->getBytesNoCopy();
    s.done.owner = this;
    s.done.action = action;
    s.done.parameter = &s;
    s.next = NULL;
    s.armed = 0;
    return true;
}

void AnathemaURE::freeSlot(UsbSlot &s) {
    OSSafeReleaseNULL(s.md);
    s.va = NULL;
}

bool AnathemaURE::armRx(UsbSlot *s) {
    if (!enabled || haltedIn || !__sync_bool_compare_and_swap(&s->armed, 0, 1)) return false;
    nRxArm++;
    took();
    IOReturn r = pipeIn->io(s->md, URE_8153_RX_BUFSZ, &s->done, 0);
    if (r != kIOReturnSuccess) {
        __sync_lock_release(&s->armed);
        haltedIn = true;
        if (rxErrors++ < 20) LOG("bulk-in io failed: 0x%x", r);
        gave();
    }
    return r == kIOReturnSuccess;
}

bool AnathemaURE::abortPipes() {
    if (pipeIn) pipeIn->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeOut) pipeOut->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (!txLock || !pipeIn || !pipeOut) return false; // partial start
    /* A pipe of a device that is gone may refuse the abort while its transfers still come back by themselves. */
    for (int i = 0; inFlight && i < kDrainMs / 10; i++) IOSleep(10);
    return power.drained(!inFlight);
}

/* A failed transfer halts its pipe (IOUSBHostPipe::clearStall), and ure(4) clears that in both its completions. */
void AnathemaURE::clearHalt(IOUSBHostPipe *pipe, volatile bool &halted, bool &tried, const char *what) {
    if (!halted || tried) return;
    tried = true;           /* a pipe that fails again at once waits for the tick */
    IOReturn r = pipe->clearStall(true);
    if (r == kIOReturnSuccess) halted = false;
    else if (rxErrors++ < 20) LOG("the %s pipe stays halted: 0x%x", what, r);
}

// Never enter the gate from a USB callback. A synchronous abort may already
// hold it and wait for this callback. Only the gated side submits new I/O.
void AnathemaURE::serviceRx(OSObject *owner, IOInterruptEventSource *, int) {
    auto *me = (AnathemaURE *)owner;
    if (!me->power.available() || me->isInactive()) return;
    if (me->power.restart) return me->restore();
    if (!me->enabled) return;
    me->clearHalt(me->pipeIn, me->haltedIn, me->triedIn, "bulk-in");
    me->clearHalt(me->pipeOut, me->haltedOut, me->triedOut, "bulk-out");
    for (UsbSlot &s : me->rx) me->armRx(&s);
}

/* Starts an interface again that we stopped ourselves: after sleep, and when the chip stopped answering. */
void AnathemaURE::restore() {
    if (!power.takeRestart()) return;
    if (enable(netif) == kIOReturnSuccess) return;
    unsigned wait = power.retry();
    publishPower();
    if (!wait) { LOG("the adapter does not come back; unplugging it, or the interface down and up, starts it again"); return; }
    LOG("the adapter is not back yet, next try in %u s", wait);
    timer->setTimeoutMS(wait * 1000);
}

/* ure_decap: walk one aggregated bulk-in transfer. Every offset is checked against the transfer length. */
void AnathemaURE::parseRx(const uint8_t *buf, uint32_t total) {
    uint32_t packets = 0, bytes = 0, errors = 0;
    uint32_t pos = 0;
    while (pos + URE_RXHDR_LEN <= total) {
        uint32_t pktlen = OSReadLittleInt32(buf, pos) & URE_RXPKT_LEN_MASK;
        uint32_t rxvlan = OSReadLittleInt32(buf, pos + 4);
        uint32_t rxcsum = OSReadLittleInt32(buf, pos + 8);
        if (pktlen < ETHER_CRC_LEN || pos + URE_RXHDR_LEN + pktlen > total) { errors++; break; }
        uint32_t flen = pktlen - ETHER_CRC_LEN;     /* drop the trailing Ethernet CRC */
        if (flen < 14 || flen > kMaxFrame) {
            errors++;
        } else if (mbuf_t m = allocatePacket(flen)) {
            const uint8_t *f = buf + pos + URE_RXHDR_LEN;
            if (mbuf_copyback(m, 0, flen, f, MBUF_DONTWAIT) == 0) {
                if (rxvlan & URE_RXPKT_IPV4) {
                    UInt32 checked = kChecksumIP, good = (rxcsum & URE_RXPKT_IPSUMBAD) ? 0 : kChecksumIP;
                    if (rxvlan & URE_RXPKT_TCP) { checked |= kChecksumTCP; if (!(rxcsum & URE_RXPKT_TCPSUMBAD)) good |= kChecksumTCP; }
                    if (rxvlan & URE_RXPKT_UDP) { checked |= kChecksumUDP; if (!(rxcsum & URE_RXPKT_UDPSUMBAD)) good |= kChecksumUDP; }
                    setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
                }
                netif->inputPacket(m, flen, IONetworkInterface::kInputOptionQueuePacket);
                packets++;
                bytes += flen;
            } else {
                freePacket(m);
                errors++;
            }
        } else {
            errors++;
        }
        pos += URE_RXHDR_LEN + ((pktlen + URE_RX_BUF_ALIGN - 1) & ~(URE_RX_BUF_ALIGN - 1));
    }
    if (packets) netif->flushInputQueue();
    if (stats) { stats->inputPackets += packets; stats->inputErrors += errors; }
    if (packets || errors) ifnet_stat_increment_in(netif->getIfnet(), packets, bytes, errors);
}

void AnathemaURE::rxDone(void *owner, void *param, IOReturn status, uint32_t bytes) {
    AnathemaURE *me = (AnathemaURE *)owner;
    UsbSlot *s = (UsbSlot *)param;
    if (status == kIOReturnSuccess) me->nRxDone++; else me->nRxFail++;
    if (status == kIOReturnSuccess && me->enabled) me->parseRx(s->va, bytes);
    if (status != kIOReturnSuccess && status != kIOReturnAborted && me->enabled) {
        me->haltedIn = true;
        if (me->rxErrors++ < 20) LOG("bulk-in error 0x%x", status);
        if (me->stats) me->stats->inputErrors++;
    }
    __sync_lock_release(&s->armed);
    if (me->enabled) me->refill->interruptOccurred(NULL, NULL, 0);
    me->gave();
}

void AnathemaURE::txDone(void *owner, void *param, IOReturn status, uint32_t) {
    AnathemaURE *me = (AnathemaURE *)owner;
    UsbSlot *s = (UsbSlot *)param;
    if (status == kIOReturnSuccess) me->nTxDone++; else me->nTxFail++;
    if (status != kIOReturnSuccess && status != kIOReturnAborted && me->enabled) {
        if (me->stats) me->stats->outputErrors++;   /* the interface's, which may be gone when we are not enabled */
        /* one that timed out was taken off the pipe, which goes on */
        if (status != kIOReturnTimeout) { me->haltedOut = true; me->refill->interruptOccurred(NULL, NULL, 0); }
    }
    IOSimpleLockLock(me->txLock);
    s->next = me->txFree;
    me->txFree = s;
    bool kick = me->txStalled;
    me->txStalled = false;
    IOSimpleLockUnlock(me->txLock);
    if (kick && me->enabled) me->queue->service(IOBasicOutputQueue::kServiceAsync);
    me->gave();
}

void AnathemaURE::tick(IOTimerEventSource *src) {
    if (!enabled) return restore();
    silent = checkLink() ? 0 : silent + 1;
    if (silent >= kLostTicks) {
        LOG("the adapter stopped answering");
        power.lost();
        quiesce();
        publishPower();
        return restore();
    }
    triedIn = triedOut = false;
    serviceRx(this, NULL, 0);
    if (rxErrors) rxErrors--;
    publishCounters();
    src->setTimeoutMS(1000);
}

void AnathemaURE::publishCounters() {
    const struct { const char *k; uint32_t v; } c[] = {
        {"rx armed", nRxArm}, {"rx done", nRxDone}, {"rx failed", nRxFail}, {"tx done", nTxDone}, {"tx failed", nTxFail},
    };
    OSDictionary *d = OSDictionary::withCapacity(5);
    if (!d) return;
    for (auto &e : c) {
        OSNumber *n = OSNumber::withNumber(e.v, 32);
        if (n) { d->setObject(e.k, n); n->release(); }
    }
    setProperty("URE Counters", d);
    d->release();
}

/* ure_encap_txpkt + ure_encap_xfer, one frame per transfer */
UInt32 AnathemaURE::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !linkUp || len < 14 || len > kMaxFrame) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    IOSimpleLockLock(txLock);
    UsbSlot *s = txFree;
    if (s) txFree = s->next;
    else txStalled = true;
    IOSimpleLockUnlock(txLock);
    if (!s) return kIOReturnOutputStall;

    OSWriteLittleInt32(s->va, 0, (uint32_t)len | URE_TXPKT_TX_FS | URE_TXPKT_TX_LS);
    OSWriteLittleInt32(s->va, 4, 0);        /* no hardware checksum offload on transmit */
    if (mbuf_copydata(m, 0, len, s->va + URE_TXHDR_LEN) != 0) {
        freePacket(m);
        IOSimpleLockLock(txLock);
        s->next = txFree; txFree = s;
        IOSimpleLockUnlock(txLock);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);
    uint32_t tlen = URE_TXHDR_LEN + (uint32_t)len;
    took();
    IOReturn r = haltedOut ? kIOReturnNotReady : pipeOut->io(s->md, tlen, &s->done, kTxTimeoutMs);
    if (r != kIOReturnSuccess) {
        gave();
        if (!haltedOut) { haltedOut = true; refill->interruptOccurred(NULL, NULL, 0); }
        IOSimpleLockLock(txLock);
        s->next = txFree; txFree = s;
        IOSimpleLockUnlock(txLock);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* ---- IOKit glue (in the shape of AnathemaAXEN) */

IOService *AnathemaURE::probe(IOService *provider, SInt32 *score) { return askedFor() ? super::probe(provider, score) : NULL; }

bool AnathemaURE::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}
IOWorkLoop *AnathemaURE::getWorkLoop() const { return workLoop; }
IOOutputQueue *AnathemaURE::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaURE::start(IOService *provider) {
    intf = OSDynamicCast(IOUSBHostInterface, provider);
    if (!intf) return false;
    intf->retain();
    advertise = ANAR_10 | ANAR_10_FD | ANAR_TX | ANAR_TX_FD;
    advertise1000 = GTCR_ADV_1000TFDX;
    allMulti = true;
    model = "RTL8153";

    txLock = IOSimpleLockAlloc();
    if (!txLock) return false;
    if (!super::start(provider)) return false;
    if (!intf->open(this)) { LOG("cannot open the USB interface"); goto fail; }
    intfOpen = true;

    {
        const StandardUSB::ConfigurationDescriptor *cd = intf->getConfigurationDescriptor();
        const StandardUSB::InterfaceDescriptor *id = intf->getInterfaceDescriptor();
        const StandardUSB::EndpointDescriptor *ed = NULL;
        uint8_t addrIn = 0, addrOut = 0;
        while (cd && id && (ed = StandardUSB::getNextEndpointDescriptor(cd, id, (const StandardUSB::Descriptor *)ed))) {
            uint8_t type = ed->bmAttributes & 3, in = ed->bEndpointAddress & 0x80;
            if (type == 2 && in) addrIn = ed->bEndpointAddress;
            else if (type == 2 && !in) { addrOut = ed->bEndpointAddress; outMaxPacket = OSSwapLittleToHostInt16(ed->wMaxPacketSize) & 0x7ff; }
        }
        if (!addrIn || !addrOut) { LOG("bulk endpoints missing"); goto fail; }
        pipeIn = intf->copyPipe(addrIn);
        pipeOut = intf->copyPipe(addrOut);
        if (!pipeIn || !pipeOut) { LOG("cannot open the bulk pipes"); goto fail; }
    }

    for (UsbSlot &s : rx)
        if (!allocSlot(s, URE_8153_RX_BUFSZ, rxDone)) { LOG("cannot allocate receive buffers"); goto fail; }
    for (UsbSlot &s : tx) {
        if (!allocSlot(s, kTxBufSize, txDone)) { LOG("cannot allocate transmit buffers"); goto fail; }
        s.next = txFree;
        txFree = &s;
    }

    /* version from PLA_TCR1; plain 8153 is 0x5c00..0x5c30 */
    {
        uint16_t ver = read2(URE_PLA_TCR1, URE_MCU_TYPE_PLA) & URE_VERSION_MASK;
        chipVer = ureRevision(ver);
        if (!chipVer) { LOG("unsupported chip version 0x%04x", ver); goto fail; }
        LOG("RTL8153 chip version 0x%04x", ver);
    }

    if (!chipPowerInit()) goto fail;
    if (!readMac()) { LOG("cannot read the MAC address"); goto fail; }

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaURE::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    {
        media = OSDictionary::withCapacity(6);
        if (!media) goto fail;
        struct { const IONetworkMedium **slot; IOMediumType type; uint64_t speed; } list[] = {
            {&mediumAuto, kIOMediumEthernetAuto, 0},
            {&medium10h, kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10000000},
            {&medium10f, kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000},
            {&medium100h, kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100000000},
            {&medium100f, kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000},
            {&medium1000, kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000},
        };
        for (auto &e : list) {
            IONetworkMedium *m = IONetworkMedium::medium(e.type, e.speed);
            if (!m) goto fail;
            IONetworkMedium::addMedium(media, m);
            *e.slot = m;
            m->release();
        }
        if (!publishMediumDictionary(media)) { LOG("cannot publish the media"); goto fail; }
        setSelectedMedium(mediumAuto);
        setCurrentMedium(mediumAuto);
    }

    refill = IOInterruptEventSource::interruptEventSource(this, serviceRx);
    if (!refill || workLoop->addEventSource(refill) != kIOReturnSuccess) goto fail;
    refill->enable();
    queue = getOutputQueue();
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s at %s, MAC %02x:%02x:%02x:%02x:%02x:%02x", model,
        outMaxPacket >= 1024 ? "SuperSpeed" : "high speed",
        macAddr.bytes[0], macAddr.bytes[1], macAddr.bytes[2], macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5]);
    return true;

fail:
    stop(provider);
    return false;
}

bool AnathemaURE::willTerminate(IOService *provider, IOOptionBits options) {
    if (workLoop) workLoop->runAction(transition, this, NULL, this);
    return super::willTerminate(provider, options);
}

void AnathemaURE::stop(IOService *provider) {
    if (workLoop) workLoop->runAction(transition, this, NULL, this);
    if (netif) { detachInterface(netif, true); stats = NULL; netif->release(); netif = NULL; }
    enabled = false;
    /* the objects themselves stay until free(), for a transfer that comes back late */
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); }
    if (refill) workLoop->removeEventSource(refill);
    if (intf && intfOpen) { intf->close(this); intfOpen = false; }
    super::stop(provider);
}

void AnathemaURE::free() {
    for (UsbSlot &s : rx) freeSlot(s);
    for (UsbSlot &s : tx) freeSlot(s);
    if (txLock) { IOSimpleLockFree(txLock); txLock = NULL; }
    OSSafeReleaseNULL(pipeIn);
    OSSafeReleaseNULL(pipeOut);
    OSSafeReleaseNULL(timer);
    OSSafeReleaseNULL(refill);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(intf);
    super::free();
}

bool AnathemaURE::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

void AnathemaURE::publishPower() {
    setProperty("URE power downs", power.downs, 32);
    setProperty("URE resumes", power.resumes, 32);
    setProperty("URE restores", power.restores, 32);
    setProperty("URE power errors", power.errors, 32);
    setProperty("URE losses", power.losses, 32);
    setProperty("URE asleep", power.asleep);
}

IOReturn AnathemaURE::registerWithPolicyMaker(IOService *maker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    IOReturn result = maker->registerPowerDriver(this, states, 2);
    setProperty("URE power registered", result == kIOReturnSuccess);
    publishPower();
    return result;
}

IOReturn AnathemaURE::transition(OSObject *owner, void *on, void *detach, void *, void *) {
    auto *me = (AnathemaURE *)owner;
    UrePower &pm = me->power;
    if (detach) {
        bool first = !pm.removed;
        pm.detach();
        if (me->enabled) me->stopQueue();
        else if (me->timer) me->timer->cancelTimeout();
        if (first || pm.drainFailed) me->abortPipes();
    } else if (!on && pm.down(me->enabled)) {
        bool ok = me->quiesce();
        me->setProperty("URE last drain", ok);
        if (!ok) LOG("USB drain failed");
        me->publishPower();
    } else if (on && pm.up()) {
        me->publishPower();
        if (pm.restart) me->refill->interruptOccurred(NULL, NULL, 0);
    }
    return kIOReturnSuccess;
}

IOReturn AnathemaURE::setPowerState(unsigned long state, IOService *) {
    if (workLoop) workLoop->runAction(transition, this, state ? this : NULL);
    return IOPMAckImplied;
}

/* ure_init */
IOReturn AnathemaURE::enable(IONetworkInterface *) {
    if (!power.available() || isInactive()) return kIOReturnOffline;
    if (enabled) return kIOReturnSuccess;
    if (power.drainFailed && !abortPipes()) { publishPower(); return kIOReturnIOError; }
    uint32_t before = ctrlErrors;
    bool ok = (!power.needsInit || chipPowerInit()) && ctrlErrors == before && nicReset();
    if (ok) {
        ifmediaInit();
        setRxFilter();
        setupPhy();
    }
    if (ok && ctrlErrors == before) {
        linkUp = false;
        rxErrors = silent = 0;
        triedIn = triedOut = false;     /* a pipe may have been left halted */
        clearHalt(pipeIn, haltedIn, triedIn, "bulk-in");
        clearHalt(pipeOut, haltedOut, triedOut, "bulk-out");
        enabled = true;
        for (UsbSlot &s : rx) {
            if (armRx(&s)) continue;
            quiesce();
            break;
        }
    }
    power.initialized(enabled);
    publishPower();
    if (!enabled) return kIOReturnIOError;
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/* ure_stop */
IOReturn AnathemaURE::disable(IONetworkInterface *) {
    power.disable();
    if (!enabled) { if (timer) timer->cancelTimeout(); return kIOReturnSuccess; }
    bool ok = quiesce();
    publishPower();
    return ok ? kIOReturnSuccess : kIOReturnIOError;
}

/* No packet comes in or goes out any more; those that wait are dropped. */
void AnathemaURE::stopQueue() {
    enabled = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    linkUp = false;
    txStalled = false;
    setLinkStatus(kIONetworkLinkValid);
}

bool AnathemaURE::quiesce() {
    if (!enabled) { timer->cancelTimeout(); return !power.drainFailed || abortPipes(); }
    stopQueue();
    bool ok = abortPipes();
    if (ok && !chipReset()) { ++power.errors; ok = false; }
    return ok;
}

IOReturn AnathemaURE::getHardwareAddress(IOEthernetAddress *addr) { *addr = macAddr; return kIOReturnSuccess; }

IOReturn AnathemaURE::setPromiscuousMode(bool active) { promisc = active; setRxFilter(); return kIOReturnSuccess; }
IOReturn AnathemaURE::setMulticastMode(bool active) { allMulti = active; setRxFilter(); return kIOReturnSuccess; }

IOReturn AnathemaURE::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    mcastHash[0] = mcastHash[1] = 0;
    for (UInt32 i = 0; i < count; i++) {
        uint32_t h = crc32Be(addrs[i].bytes, 6) >> 26;
        if (h < 32) mcastHash[0] |= (1u << h);
        else mcastHash[1] |= (1u << (h - 32));
    }
    setRxFilter();
    return kIOReturnSuccess;
}

/* the chip verifies IPv4/TCP/UDP checksums on receive; transmit checksums are left to the stack */
IOReturn AnathemaURE::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP || isOutput) return kIOReturnUnsupported;
    *mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
    return kIOReturnSuccess;
}

IOReturn AnathemaURE::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        advertise = ANAR_10 | ANAR_10_FD | ANAR_TX | ANAR_TX_FD;
        advertise1000 = GTCR_ADV_1000TFDX;
    } else {
        advertise = medium == medium10h ? ANAR_10 : medium == medium10f ? ANAR_10_FD :
                    medium == medium100h ? ANAR_TX : medium == medium100f ? ANAR_TX_FD : 0;
        advertise1000 = medium == medium1000 ? GTCR_ADV_1000TFDX : 0;
    }
    setSelectedMedium(medium);
    if (enabled) setupPhy();
    return kIOReturnSuccess;
}

const OSString *AnathemaURE::newVendorString() const { return OSString::withCString("Realtek"); }
const OSString *AnathemaURE::newModelString() const { return OSString::withCString(model ? model : "RTL8153"); }
