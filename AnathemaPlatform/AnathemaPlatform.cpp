// AnathemaPlatform: what a PC laptop keeps behind ACPI.
//   AnathemaEC        PNP0C09  serves the embedded controller's address space to the firmware's AML
//   AnathemaBattery   PNP0C0A  publishes an AppleSmartBattery power source for powerd and the menu bar
//   AnathemaLid       PNP0C0D  reports the lid switch to the root domain, which may sleep the machine (boot-arg anlid_sleep=0: it does not)
//   AnathemaBacklight          the panel's _BCL/_BCM/_BQC as its display's brightness parameter, and its keys
// They follow the firmware's Notify()s. Without ACPI events (boot-arg anacpi_events) they poll, and on a machine with an
// embedded controller they do both: its firmware sends most Notify()s from the controller's query methods (_Qxx), which
// nothing runs yet.
#include <IOKit/IOService.h>
// RootDomain.h in this SDK uses these without declaring them
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/graphics/IODisplay.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDDeviceKeys.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <pexpert/pexpert.h>
#include "acpi_power.h"
#include "lid.h"
#include "lps0.h"
#include "standby.h"
#include "poll_power.h"
#include "storage_trace.h"

static IOACPIPlatformDevice *acpiDevice(IORegistryEntry *e) {
    return e && e->metaCast("IOACPIPlatformDevice") ? static_cast<IOACPIPlatformDevice *>(e) : nullptr;
}
static OSObject *evaluate(IOACPIPlatformDevice *d, const char *name, OSObject **args = nullptr, int count = 0) {
    OSObject *result = nullptr;
    if (!d || d->evaluateObject(name, &result, args, count, 0) != kIOReturnSuccess)
        return nullptr;
    return result;
}
static bool integer(IOACPIPlatformDevice *d, const char *name, uint64_t *out) {
    OSObject *o = evaluate(d, name);
    OSNumber *n = OSDynamicCast(OSNumber, o);
    if (n) *out = n->unsigned64BitValue();
    bool ok = n != nullptr;
    OSSafeReleaseNULL(o);
    return ok;
}
/* a package's numbers (other element types read as 0) */
static size_t numbers(IOACPIPlatformDevice *d, const char *name, uint64_t *out, size_t max) {
    OSObject *o = evaluate(d, name);
    OSArray *a = OSDynamicCast(OSArray, o);
    size_t n = 0;
    if (a)
        for (; n < a->getCount() && n < max; n++) {
            OSNumber *v = OSDynamicCast(OSNumber, a->getObject((unsigned)n));
            out[n] = v ? v->unsigned64BitValue() : 0;
        }
    OSSafeReleaseNULL(o);
    return n;
}
/* the first device in the ACPI plane that `want` accepts, retained */
static IOACPIPlatformDevice *findDevice(bool (*want)(IOACPIPlatformDevice *)) {
    const IORegistryPlane *plane = IORegistryEntry::getPlane("IOACPIPlane");
    IORegistryIterator *it = plane ? IORegistryIterator::iterateOver(plane, kIORegistryIterateRecursively) : nullptr;
    IOACPIPlatformDevice *found = nullptr;
    while (it) {
        IORegistryEntry *e = it->getNextObject();
        if (!e) break;
        IOACPIPlatformDevice *d = acpiDevice(e);
        if (d && want(d)) { d->retain(); found = d; break; }
    }
    OSSafeReleaseNULL(it);
    return found;
}

static bool isEC(IOACPIPlatformDevice *d) {
    OSString *matched = nullptr, *id = OSString::withCString("PNP0C09");
    bool yes = id && d->compareName(id, &matched);
    OSSafeReleaseNULL(id);
    return yes;
}

// ---------------------------------------------------------------- base: read the firmware again when it says so

class AnathemaPolled : public IOService {
    OSDeclareAbstractStructors(AnathemaPolled)
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    UInt32 period;                  // 0: only when notified
    UInt32 every;                   // what it polls with if notifications do not say it all
    bool looked;
    UInt32 retryMS;
    PollPower power;

    static IOReturn changePower(OSObject *owner, void *on, void *, void *, void *) {
        auto *p = (AnathemaPolled *)owner;
        switch (p->power.transition(on != nullptr)) {
        case PollPower::Pause:
            p->timer->disable();
            p->timer->cancelTimeout();
            p->setProperty("Anathema polling paused", true);
            break;
        case PollPower::Restart:
            p->setProperty("Anathema polling paused", false);
            p->setProperty("Anathema polling resumes", p->power.resumes, 32);
            p->timer->enable();
            p->again();
            break;
        case PollPower::Unchanged:
            break;
        }
        return kIOReturnSuccess;
    }
    static void fired(OSObject *owner, IOTimerEventSource *) {
        AnathemaPolled *p = (AnathemaPolled *)owner;
        if (p->power.paused) return;
        if (!p->looked) {
            p->looked = true;
            IOACPIPlatformDevice *ec = findDevice(isEC);
            if (ec || p->getPlatform()->getProperty("AnathemaACPIEvents") != kOSBooleanTrue) p->period = p->every;
            OSSafeReleaseNULL(ec);
            p->ready();
        }
        p->retryMS = 0;
        p->poll(p->power.takeRefresh());
        UInt32 next = p->retryMS ? p->retryMS : p->period;
        if (next) p->timer->setTimeoutMS(next);
    }
protected:
    void retryAfter(UInt32 ms) { retryMS = ms; }
    virtual void poll(bool resumed) = 0;
    virtual void ready() {}         // once, before the first poll: every device of the namespace exists by now
    void again() { if (timer) timer->setTimeoutMS(1); }
    // `polling`: how often, in ms, where notifications are missing (an embedded controller, or no ACPI events)
    // and `anyway` what any machine does (0: nothing)
    bool run(IOService *provider, UInt32 first, UInt32 polling, UInt32 anyway) {
        every = polling;
        period = anyway;
        loop = IOWorkLoop::workLoop();
        timer = loop ? IOTimerEventSource::timerEventSource(this, fired) : nullptr;
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) {
            OSSafeReleaseNULL(timer);
            OSSafeReleaseNULL(loop);
            return false;
        }
        setProperty("Anathema polling paused", false);
        setProperty("Anathema polling resumes", (unsigned)0, 32);
        static IOPMPowerState states[2] = {
            {kIOPMPowerStateVersion1, 0, 0, 0},
            {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
        };
        PMinit();
        provider->joinPMtree(this);
        if (registerPowerDriver(this, states, 2) != kIOReturnSuccess || makeUsable() != kIOReturnSuccess) {
            PMstop();
            timer->disable();
            loop->removeEventSource(timer);
            OSSafeReleaseNULL(timer);
            OSSafeReleaseNULL(loop);
            return false;
        }
        registerService();
        timer->setTimeoutMS(first);
        return true;
    }
    static IOReturn interested(void *target, void *, UInt32 type, IOService *, void *, vm_size_t) {
        if (type == kIOACPIMessageDeviceNotification) ((AnathemaPolled *)target)->again();
        return kIOReturnSuccess;
    }
    // notifications of another device than the provider
    void follow(IOService *other) { other->registerInterest(gIOGeneralInterest, interested, this); }
public:
    IOReturn setPowerState(unsigned long state, IOService *) override {
        // Drain any in-flight EC transaction on the timer's own gate before
        // acknowledging. Notifications racing the pause see a disabled timer.
        loop->runAction(changePower, this, state ? this : nullptr);
        return IOPMAckImplied;
    }
    IOReturn message(UInt32 type, IOService *provider, void *argument) override {
        if (type != kIOACPIMessageDeviceNotification) return IOService::message(type, provider, argument);
        again();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndAbstractStructors(AnathemaPolled, IOService)

// ---------------------------------------------------------------- embedded controller

static inline uint8_t inb_(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outb_(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }

class AnathemaEC : public IOService {
    OSDeclareDefaultStructors(AnathemaEC)
    IOLock *lock;
    uint16_t dataPort, commandPort;
    int failures;
    bool readSeen;

    bool wait(uint8_t mask, uint8_t want) {
        for (int i = 0; i < 2000; i++, IODelay(i < 100 ? 2 : 50))
            if ((inb_(commandPort) & mask) == want) return true;
        return false;
    }
    bool inputFree() { return wait(2, 0); }
    bool outputReady() { return wait(1, 1); }
    bool access(uint8_t address, uint8_t *value, bool write) {
        if (!inputFree()) return false;
        outb_(commandPort, write ? 0x81 : 0x80);
        if (!inputFree()) return false;
        outb_(dataPort, address);
        if (write) {
            if (!inputFree()) return false;
            outb_(dataPort, *value);
            return inputFree();
        }
        if (!outputReady()) return false;
        *value = inb_(dataPort);
        return true;
    }
    static IOReturn handle(UInt32 operation, IOACPIAddress address, UInt64 *value, UInt32 bitWidth, UInt32,
                           void *context) {
        AnathemaEC *ec = (AnathemaEC *)context;
        uint8_t *bytes = (uint8_t *)value;
        if (!value || !ecTransferFits(address.addr64, bitWidth) ||
            (operation != kIOACPIAddressSpaceOpRead && operation != kIOACPIAddressSpaceOpWrite))
            return kIOReturnBadArgument;
        bool write = operation == kIOACPIAddressSpaceOpWrite;
        if (!write) *value = 0;
        IOReturn r = kIOReturnSuccess;
        IOLockLock(ec->lock);
        for (UInt32 i = 0; i < (bitWidth + 7) / 8; i++)
            if (!ec->access((uint8_t)(address.addr64 + i), bytes + i, write)) {
                if (ec->failures++ < 8)
                    IOLog("AnathemaEC: %s 0x%02llx timed out (status 0x%02x)\n", write ? "write" : "read",
                          address.addr64 + i, inb_(ec->commandPort));
                r = kIOReturnTimeout;
                break;
            }
        if (r == kIOReturnSuccess && !write && !ec->readSeen) {
            ec->readSeen = true;
            ec->setProperty("AnathemaEC read", true);
        }
        IOLockUnlock(ec->lock);
        return r;
    }

public:
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *d = acpiDevice(provider);
        if (!d || !IOService::start(provider) || !(lock = IOLockAlloc())) return false;
        dataPort = 0x62;
        commandPort = 0x66;
        OSObject *o = evaluate(d, "_CRS");
        if (OSData *crs = OSDynamicCast(OSData, o))
            ec_ports((const uint8_t *)crs->getBytesNoCopy(), crs->getLength(), &dataPort, &commandPort);
        OSSafeReleaseNULL(o);
        IOReturn r = d->registerAddressSpaceHandler(kIOACPIAddressSpaceIDEmbeddedController, handle, this, 0);
        IOLog("AnathemaEC: ports 0x%x/0x%x, address space handler 0x%x\n", dataPort, commandPort, r);
        if (r != kIOReturnSuccess) return false;
        // tell the AML the space is there: many firmwares test this flag before touching the controller
        OSObject *args[2] = {OSNumber::withNumber(3, 32), OSNumber::withNumber(1, 32)};
        OSObject *res = evaluate(d, "_REG", args, 2);
        OSSafeReleaseNULL(res);
        OSSafeReleaseNULL(args[0]);
        OSSafeReleaseNULL(args[1]);
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaEC, IOService)

// ---------------------------------------------------------------- battery

// the class name is the point: powerd and tools look the power source up as AppleSmartBattery
class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)
    const OSSymbol *updateTime;
    void number(const char *key, uint64_t v) {
        if (OSNumber *n = OSNumber::withNumber(v, 32)) { setProperty(key, n); n->release(); }
    }
public:
    void publish(const BatteryInfo &i, const BatteryState &s, bool online) {
        setBatteryInstalled(true);
        setExternalConnected(online);
        setExternalChargeCapable(online);
        setIsCharging(s.charging);
        setCurrentCapacity(s.percent);
        setMaxCapacity(100);
        setVoltage(s.voltage_mv);
        setAmperage(s.amperage_ma);
        setCycleCount(i.cycles);
        setTimeRemaining(s.minutes < 0 ? 0 : s.minutes);
        setAtCriticalLevel(s.critical);
        number("AppleRawCurrentCapacity", s.current_mah);
        number("AppleRawMaxCapacity", i.full_mah);
        number("NominalChargeCapacity", i.full_mah);
        number("DesignCapacity", i.design_mah);
        number("InstantAmperage", (uint32_t)s.amperage_ma);
        number("AvgTimeToEmpty", s.discharging && s.minutes >= 0 ? s.minutes : 65535);
        number("AvgTimeToFull", s.charging && s.minutes >= 0 ? s.minutes : 65535);
        setProperty("FullyCharged", s.full ? kOSBooleanTrue : kOSBooleanFalse);
        // powerd gives no time remaining for a minute after the power source changed, and then not before it hears of
        // the battery again: with this in it every publication is news, also when nothing changed
        clock_sec_t seconds;
        clock_usec_t microseconds;
        clock_get_calendar_microtime(&seconds, &microseconds);
        if (OSNumber *n = OSNumber::withNumber(seconds, 32)) {
            if (!updateTime) updateTime = OSSymbol::withCString("UpdateTime");
            setPSProperty(updateTime, n);
            n->release();
        }
        updateStatus();
    }
    void removed(bool online) {
        setBatteryInstalled(false);
        setExternalConnected(online);
        setIsCharging(false);
        setCurrentCapacity(0);
        setAmperage(0);
        setTimeRemaining(0);
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

class AnathemaBattery : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaBattery)
    IOACPIPlatformDevice *device, *adapter;
    AppleSmartBattery *source;
    BatteryInfo info;
    bool haveInfo, newInfo, logged;

    static bool isAdapter(IOACPIPlatformDevice *d) { return d->validateObject("_PSR") == kIOReturnSuccess; }

    void ready() override {
        adapter = findDevice(isAdapter);
        if (adapter) follow(adapter);       // plugging it in or out changes what the battery does
    }
    void poll(bool resumed) override {
        uint64_t status = 0;
        uint64_t n[24];
        if (integer(device, "_STA", &status) && !(status & 0x10)) {       // slot empty
            if (source && source->batteryInstalled()) {
                // powerd goes on showing the last state: no Mac has a battery that comes out while it runs. Taking the
                // power source away does not help, the next one is then called InternalBattery-1.
                uint64_t online = 1;
                if (adapter) integer(adapter, "_PSR", &online);
                source->removed(online);
                IOLog("AnathemaBattery: removed\n");
            }
            haveInfo = logged = false;
            return;
        }
        bool update = __atomic_exchange_n(&newInfo, false, __ATOMIC_ACQUIRE);
        if (!haveInfo || update || resumed) {
            size_t c = numbers(device, "_BIX", n, 24);
            haveInfo = c && battery_info(n, c, 1, &info);
            if (!haveInfo) {
                c = numbers(device, "_BIF", n, 24);
                haveInfo = c && battery_info(n, c, 0, &info);
            }
            if (!haveInfo) return;
        }
        uint64_t online = 0;
        bool knowAC = adapter && integer(adapter, "_PSR", &online);
        BatteryState s;
        size_t c = numbers(device, "_BST", n, 4);
        if (!battery_state(n, c, &info, (int)online, &s)) return;
        if (!knowAC) online = !s.discharging;
        if (!source) {
            source = OSTypeAlloc(AppleSmartBattery);
            if (!source || !source->init() || !source->attach(this)) { OSSafeReleaseNULL(source); return; }
            source->start(this);
            source->publish(info, s, online);
            source->registerService();
        } else {
            source->publish(info, s, online);
        }
        if (!logged) {
            logged = true;
            IOLog("AnathemaBattery: %u%%, %u/%u mAh, %s\n", s.percent, s.current_mah, info.full_mah,
                  online ? "on ac" : "on battery");
        }
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        return run(provider, 1000, 10000, 60000);
    }
    IOReturn message(UInt32 type, IOService *provider, void *argument) override {
        // 0x80: the state changed; 0x81: the information (another battery, another full charge)
        if (type == kIOACPIMessageDeviceNotification && argument && *(UInt32 *)argument == 0x81)
            __atomic_store_n(&newInfo, true, __ATOMIC_RELEASE);
        return AnathemaPolled::message(type, provider, argument);
    }
};
OSDefineMetaClassAndStructors(AnathemaBattery, AnathemaPolled)

// ---------------------------------------------------------------- lid

class AnathemaLid : public AnathemaPolled {
    OSDeclareDefaultStructors(AnathemaLid)
    enum { kIOPMSetValue = 1 << 16 };       // xnu iokit/IOKit/pwr_mgt/IOPMPrivate.h
    IOACPIPlatformDevice *device;
    LidState lid;
    bool maySleep, observe;

    // Report only the two-integer _PRW used on this laptop. An advertised
    // GPE is not necessarily routed, enabled or capable of waking from S0.
    void describeWake() {
        OSObject *result = evaluate(device, "_PRW");
        auto *prw = OSDynamicCast(OSArray, result);
        if (prw && prw->getCount() == 2) {
            auto *event = OSDynamicCast(OSNumber, prw->getObject(0));
            auto *deepest = OSDynamicCast(OSNumber, prw->getObject(1));
            if (event && deepest && event->unsigned64BitValue() <= 255 && deepest->unsigned64BitValue() <= 5) {
                setProperty("AnathemaLid wake GPE", event);
                setProperty("AnathemaLid deepest S-state", deepest);
                setProperty("AnathemaLid has PSW", device->validateObject("_PSW") == kIOReturnSuccess);
            }
        }
        OSSafeReleaseNULL(result);
    }

    void poll(bool resumed) override {
        if (resumed) setProperty("AnathemaLid valid", false);
        uint64_t open = 0;
        bool valid = integer(device, "_LID", &open);
        LidState::Change change = lid.sample(valid, open, resumed);
        if (change == LidState::Invalid) {
            setProperty("AnathemaLid errors", lid.errors, 32);
            setProperty("AnathemaLid valid", false);
            retryAfter(1000);
            return;
        }
        if (change == LidState::Confirm) { retryAfter(100); return; }
        if (getProperty("AnathemaLid valid") != kOSBooleanTrue) setProperty("AnathemaLid valid", true);
        if (change == LidState::None) return;
        bool now = lid.stable == 1, opened = change == LidState::Opened;
        setProperty("AnathemaLid closed", now);
        setProperty("AnathemaLid closes", lid.closes, 32);
        setProperty("AnathemaLid opens", lid.opens, 32);
        if (observe) return;
        setProperty("AppleClamshellState", now ? kOSBooleanTrue : kOSBooleanFalse);
        IOPMrootDomain *root = getPMRootDomain();
        if (root && maySleep) {
            // IOGraphics waits for this resource (IOFramebuffer.cpp, clamshellHandler) and only then tells the root domain
            // that a closed lid may sleep the machine (kIOPMEnableClamshell); without it the lid never counts
            publishResource(kAppleClamshellStateKey, now ? kOSBooleanTrue : kOSBooleanFalse);
            // with kIOPMSetValue somebody opened it, which counts as the user and lights the display; without, it is open
            root->receivePowerNotification(now ? kIOPMClamshellClosed : kIOPMClamshellOpened | (opened ? kIOPMSetValue : 0));
        } else if (root) {
            // What the root domain would publish and tell its clients, without it taking part: once it knows of a lid it
            // sleeps when that closes. kIOPMDisableClamshell does not hold it back, since IOGraphics turns that off
            // again for a built-in display.
            root->setProperty("AppleClamshellState", now ? kOSBooleanTrue : kOSBooleanFalse);
            root->setProperty("AppleClamshellCausesSleep", kOSBooleanFalse);
            root->messageClients(kIOPMMessageClamshellStateChange, (void *)(uintptr_t)(now ? kClamshellStateBit : 0));
        }
        IOLog("AnathemaLid: lid %s\n", now ? "closed" : "open");
    }

public:
    bool start(IOService *provider) override {
        device = acpiDevice(provider);
        if (!device || !AnathemaPolled::start(provider)) return false;
        // In observation mode even a machine booted with its lid shut must
        // not receive clamshell properties, resources or power notifications.
        if (getProperty("AnathemaLidWakeInfo") == kOSBooleanTrue) describeWake();
        observe = getProperty("AnathemaLidObserveOnly") == kOSBooleanTrue;
        setProperty("AnathemaLid observing", observe);
        setProperty("AnathemaLid valid", false);
        setProperty("AnathemaLid errors", (unsigned)0, 32);
        // The root domain hears of the lid and decides whether a closed one sleeps the machine, unless boot-arg
        // anlid_sleep=0 keeps it out. Display and system sleep also depend on the active power policy.
        uint32_t on = 1;
        PE_parse_boot_argn("anlid_sleep", &on, sizeof(on));
        maySleep = on;
        return run(provider, 1000, 1000, 0);
    }
};
OSDefineMetaClassAndStructors(AnathemaLid, AnathemaPolled)

// ---------------------------------------------------------------- brightness keys

// The firmware only says that a key was pressed. Sent on as the keyboard usages macOS knows, so that it moves the
// brightness itself, with its usual picture on the screen.
class AnathemaHotKeys : public IOHIDDevice {
    OSDeclareDefaultStructors(AnathemaHotKeys)
public:
    enum { kBrightnessUp = 1, kBrightnessDown = 2 };
    static constexpr uint8_t kDescriptor[] = {
        0x05, 0x01, 0x09, 0x06, 0xa1, 0x01,                                     // a keyboard, so that it is one to macOS
        0x05, 0x0c, 0x15, 0x00, 0x25, 0x01, 0x09, 0x6f, 0x09, 0x70,             // consumer: brightness up, down
        0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x01, 0xc0,
    };
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        *descriptor = IOBufferMemoryDescriptor::withBytes(kDescriptor, sizeof(kDescriptor), kIODirectionOut);
        return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    OSString *newTransportString() const override { return OSString::withCString("ACPI"); }
    OSString *newManufacturerString() const override { return OSString::withCString("Anathema"); }
    OSString *newProductString() const override { return OSString::withCString("Laptop Hot Keys"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x1209, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0xa703, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x41435049, 32); }
    void press(uint8_t keys) {
        const uint8_t reports[2] = {keys, 0};
        for (const uint8_t &report : reports) {
            IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::withBytes(&report, 1, kIODirectionOut);
            if (d) { handleReport(d, kIOHIDReportTypeInput, 0); d->release(); }
        }
    }
    static AnathemaHotKeys *publish(IOService *on) {
        AnathemaHotKeys *h = OSTypeAlloc(AnathemaHotKeys);
        if (h && h->init()) {
            h->setProperty("HIDDefaultBehavior", "");       // what 27's IOHIDEventDriver matches
            if (h->attach(on)) {
                if (h->start(on)) { h->registerService(); return h; }
                h->detach(on);
            }
        }
        OSSafeReleaseNULL(h);
        return nullptr;
    }
};
constexpr uint8_t AnathemaHotKeys::kDescriptor[];
OSDefineMetaClassAndStructors(AnathemaHotKeys, IOHIDDevice)

// ---------------------------------------------------------------- backlight

// What IOGraphics (its published source) wants of a laptop: a service named "backlight" before the first framebuffer is
// opened, a framebuffer that says its connection is built in (AnathemaFB does, for the display adapter named in
// AnathemaPanelAdapter), and then, below "backlight", the IODisplayParameterHandler that makes the display's
// "brightness" parameter: here the panel's _BCL/_BCM/_BQC. It also makes the "dsyp" one (the display's power: off, dimmed,
// on): without it IOGraphics takes brightness for that, on a scale of 255, and the panel wakes up at a quarter.
//
// 27's own brightness slider does not get here: its corebrightnessd keeps the value to itself on this machine, and
// nothing in the registry changes. So a brightness key moves the panel here as well as the slider there.
enum { kBrightnessRange = 1024, kBrightnessStep = kBrightnessRange / 16 };

class AnathemaBacklight : public IODisplayParameterHandler {
    OSDeclareDefaultStructors(AnathemaBacklight)
    IOACPIPlatformDevice *output;
    IODisplay *display;
    AnathemaHotKeys *keys;
    uint64_t levels[103];       // [0] and [1] are the defaults on AC and on battery
    size_t count;
    uint32_t value;             // 0..kBrightnessRange, as last set or read
    uint32_t power;             // kIODisplayPowerState...

    void range(uint64_t *min, uint64_t *max) {
        *min = ~0ull; *max = 0;
        for (size_t i = 2; i < count; i++) {
            if (levels[i] > *max) *max = levels[i];
            if (levels[i] < *min) *min = levels[i];
        }
    }
    void set(uint32_t v) {
        value = v > kBrightnessRange ? kBrightnessRange : v;
        apply();
    }
    void apply() {
        uint64_t min, max, best = levels[2];
        range(&min, &max);
        uint32_t shown = power == kIODisplayPowerStateOff ? 0 : power == kIODisplayPowerStateMinUsable ? value / 2 : value;
        uint64_t want = min + ((max - min) * shown + kBrightnessRange / 2) / kBrightnessRange;
        for (size_t i = 2; i < count; i++) {
            uint64_t a = levels[i] > want ? levels[i] - want : want - levels[i];
            uint64_t b = best > want ? best - want : want - best;
            if (a < b) best = levels[i];
        }
        OSObject *arg = OSNumber::withNumber(best, 32);
        OSObject *result = evaluate(output, "_BCM", &arg, 1);
        OSSafeReleaseNULL(result);
        OSSafeReleaseNULL(arg);
        setProperty("AnathemaBrightness", best, 32);
    }
    void read() {
        uint64_t min, max, now;
        range(&min, &max);
        if (!integer(output, "_BQC", &now) || now < min || now > max || max == min) return;
        value = (uint32_t)(((now - min) * kBrightnessRange + (max - min) / 2) / (max - min));
        setProperty("AnathemaBrightness", now, 32);
    }
    const OSSymbol *brightnessKey, *powerKey;
    void publish() {
        if (!display) return;
        OSDictionary *old = OSDynamicCast(OSDictionary, display->getProperty(kIODisplayParametersKey));
        OSDictionary *all = old ? OSDictionary::withDictionary(old) : OSDictionary::withCapacity(2);
        if (!all) return;
        all->removeObject(brightnessKey);       // a copy of the dictionary still shares what is in it
        IODisplay::addParameter(all, brightnessKey, 0, kBrightnessRange);
        IODisplay::setParameter(all, brightnessKey, value);
        IODisplay::addParameter(all, powerKey, kIODisplayPowerStateOff, kIODisplayPowerStateOn);
        IODisplay::setParameter(all, powerKey, power);
        display->setProperty(kIODisplayParametersKey, all);
        all->release();
    }
    void step(int by, uint8_t pressed) {
        int v = (int)value + by;
        set(v < 0 ? 0 : (uint32_t)v);
        publish();
        if (keys) keys->press(pressed);
    }
    static IOReturn notified(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t) {
        AnathemaBacklight *self = (AnathemaBacklight *)target;
        if (type != kIOACPIMessageDeviceNotification || !argument) return kIOReturnSuccess;
        switch (*(UInt32 *)argument) {
        case 0x86: self->step(kBrightnessStep, AnathemaHotKeys::kBrightnessUp); break;
        case 0x87: self->step(-kBrightnessStep, AnathemaHotKeys::kBrightnessDown); break;
        default:   if (self->power == kIODisplayPowerStateOn) { self->read(); self->publish(); } break;  // set by the firmware
        }
        return kIOReturnSuccess;
    }

public:
    bool startPanel(IOService *provider, IOACPIPlatformDevice *panel) {
        brightnessKey = OSSymbol::withCString(kIODisplayBrightnessKey);
        powerKey = OSSymbol::withCString(kIODisplayPowerStateKey);
        output = panel;
        count = numbers(output, "_BCL", levels, 103);
        if (count < 4 || !start(provider)) return false;
        value = kBrightnessRange;
        if (output->validateObject("_BQC") == kIOReturnNotFound) {
            auto *adapter = findDevice([](IOACPIPlatformDevice *d) {
                return d->validateObject("_PSR") == kIOReturnSuccess;
            });
            uint64_t online = 0;
            if (adapter && integer(adapter, "_PSR", &online) && online <= 1)
                value = initial_brightness(levels, count, online != 0, kBrightnessRange);
            OSSafeReleaseNULL(adapter);
        }
        power = kIODisplayPowerStateOn;
        read();
        keys = AnathemaHotKeys::publish(this);
        output->registerInterest(gIOGeneralInterest, notified, this);
        IOLog("AnathemaBacklight: %zu levels, now %u/%u\n", count - 2, value, kBrightnessRange);
        registerService();
        return true;
    }
    bool setDisplay(IODisplay *d) override { display = d; return true; }
    bool doIntegerSet(OSDictionary *, const OSSymbol *name, UInt32 v) override {
        if (name == powerKey) { power = v; apply(); return true; }
        if (name != brightnessKey) return false;
        set(v);
        return true;
    }
    bool doDataSet(const OSSymbol *, OSData *) override { return false; }
    bool doUpdate() override { publish(); return true; }
    // without a display: IORegistryEntrySetCFProperty(service, CFSTR("AnathemaBrightness"), percent)
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *d = OSDynamicCast(OSDictionary, properties);
        OSNumber *n = d ? OSDynamicCast(OSNumber, d->getObject("AnathemaBrightness")) : nullptr;
        if (!n) return kIOReturnUnsupported;
        uint32_t percent = n->unsigned32BitValue();
        set((percent > 100 ? 100 : percent) * kBrightnessRange / 100);
        publish();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(AnathemaBacklight, IODisplayParameterHandler)

class AnathemaPanel : public IOService {
    OSDeclareDefaultStructors(AnathemaPanel)
    static bool hasBrightness(IOACPIPlatformDevice *d) {
        return d->validateObject("_BCL") == kIOReturnSuccess && d->validateObject("_BCM") == kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *panel = findDevice(hasBrightness);
        if (!panel || !IOService::start(provider)) return false;
        // the display adapter is the parent in the namespace; its _ADR is the device and function on PCI bus 0
        IORegistryEntry *adapter = panel->copyParentEntry(IORegistryEntry::getPlane("IOACPIPlane"));
        if (OSObject *address = adapter ? adapter->getProperty("_ADR") : nullptr) setProperty("AnathemaPanelAdapter", address);
        OSSafeReleaseNULL(adapter);
        AnathemaBacklight *b = OSTypeAlloc(AnathemaBacklight);
        if (!b || !b->init() || !b->attach(this)) { OSSafeReleaseNULL(b); return false; }
        if (!b->startPanel(this, panel)) { b->detach(this); b->release(); return false; }
        setName("backlight");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AnathemaPanel, IOService)

// The Intel power engine lists the firmware entry points for low-power S0.
// Only query capabilities and device constraints. The other functions can
// switch device power and require a complete quiesce and restore sequence.
#include "lpit.h"

class AnathemaLowPower : public IOService {
    OSDeclareDefaultStructors(AnathemaLowPower)
    IOMemoryMap *counterMap;

    static OSObject *query(IOACPIPlatformDevice *device, const uint8_t *uuid, unsigned revision, bool devices) {
        OSObject *args[] = { OSData::withBytes(uuid, 16), OSNumber::withNumber(revision, 32),
                             OSNumber::withNumber(devices ? 1ULL : 0ULL, 32), OSArray::withCapacity(1) };
        OSObject *result = nullptr;
        if (args[0] && args[1] && args[2] && args[3]) result = evaluate(device, "_DSM", args, 4);
        for (auto &arg : args) OSSafeReleaseNULL(arg);
        return result;
    }

    uint64_t functions(IOACPIPlatformDevice *device, const uint8_t *uuid, unsigned revision, const char *key) {
        uint64_t supported = 0;
        OSObject *result = query(device, uuid, revision, false);
        if (OSData *mask = OSDynamicCast(OSData, result)) {
            unsigned n = mask->getLength();
            if (n && n <= 8) {
                supported = LowPower::little((const uint8_t *)mask->getBytesNoCopy(), n);
                setProperty(key, supported, 64);
            }
        }
        OSSafeReleaseNULL(result);
        return supported;
    }

    static bool rowsMatch(OSDictionary *targets) {
        return LowPower::Standby::inventory(targets->getCount(), [targets](const char *path, const char *expected) {
            auto *label = OSDynamicCast(OSString, targets->getObject(path));
            return label && label->isEqualTo(expected);
        });
    }

    // The P1 describes a device as (descriptor, enabled, (0, (0xff,
    // minimum D-state [, function state]))). These are requirements, never
    // evidence that any of the devices has actually reached its target.
    bool constraints(OSArray *rows, OSDictionary *targets) {
        setProperty("Anathema target rows", rows ? rows->getCount() : 0U, 32);
        if (!rows || !targets || !rows->getCount() || rows->getCount() > 120) return false;
        for (unsigned i = 0; i < rows->getCount(); ++i) {
            auto *row = OSDynamicCast(OSArray, rows->getObject(i));
            if (!row || row->getCount() != 3) return false;
            auto *name = OSDynamicCast(OSString, row->getObject(0));
            auto *enabled = OSDynamicCast(OSNumber, row->getObject(1));
            if (!name || !enabled || enabled->unsigned64BitValue() > 1) return false;
            if (!enabled->unsigned64BitValue()) continue;
            auto *group = OSDynamicCast(OSArray, row->getObject(2));
            if (!group || group->getCount() != 2) return false;
            auto *zero = OSDynamicCast(OSNumber, group->getObject(0));
            auto *rule = OSDynamicCast(OSArray, group->getObject(1));
            if (!zero || !rule || rule->getCount() < 2 || rule->getCount() > 3) return false;
            auto *scope = OSDynamicCast(OSNumber, rule->getObject(0));
            auto *state = OSDynamicCast(OSNumber, rule->getObject(1));
            bool hasFunction = rule->getCount() == 3;
            auto *function = hasFunction ? OSDynamicCast(OSNumber, rule->getObject(2)) : nullptr;
            if (!scope || !state || (hasFunction && !function)) return false;
            auto *label = LowPower::target(zero->unsigned64BitValue(), scope->unsigned64BitValue(),
                state->unsigned64BitValue(), hasFunction, function ? function->unsigned64BitValue() : 0);
            const char *path = name->getCStringNoCopy();
            if (!label || !LowPower::deviceDescriptor(path, name->getLength()) || targets->getObject(path)) {
                setProperty("Anathema rejected target index", i, 32);
                return false;
            }
            OSString *value = OSString::withCString(label);
            if (!value) return false;
            bool added = targets->setObject(path, value);
            value->release();
            if (!added) return false;
        }
        return targets->getCount() > 0;
    }

public:
    bool start(IOService *provider) override {
        IOACPIPlatformDevice *d = acpiDevice(provider);
        if (!d) return false;
        // The platform may still be enumerating its devices. Consult the
        // original FADT directly, before startSleep publishes its properties.
        const OSData *fadt = d->getACPITableData("FACP");
        if (!fadt || fadt->getLength() < 116 ||
            !(((const uint8_t *)fadt->getBytesNoCopy())[114] & 0x20) ||
            !IOService::start(provider)) return false;
        const uint8_t intel[] = {0xa0,0x40,0xeb,0xc4,0xd2,0x6c,0xe2,0x11,0xbc,0xfd,0x08,0x00,0x20,0x0c,0x9a,0x66};
        const uint8_t ms[] = {0x56,0x0d,0xe0,0x11,0x64,0xce,0xce,0x47,0x83,0x7b,0x1f,0x89,0x8f,0x9a,0xa4,0x61};
        uint64_t mask = functions(d, intel, 1, "Anathema LPS0 functions");
        uint64_t msMask = functions(d, ms, 0, "Anathema LPS0 MS functions");
        bool profile = false;

        const OSData *table = d->getACPITableData("LPIT");
        LowPower::Counter counter;
        const auto *data = table ? (const uint8_t *)table->getBytesNoCopy() : nullptr;
        if (data && LowPower::counter(data, table->getLength(), counter) &&
            LowPower::supported(data, table->getLength(), counter)) {
            if ((mask & 3) == 3) {
                OSObject *result = query(d, intel, 1, true);
                auto *targets = OSDictionary::withCapacity(32);
                bool valid = constraints(OSDynamicCast(OSArray, result), targets);
                if (valid) valid = setProperty("Anathema device targets", targets);
                setProperty("Anathema targets valid", valid);
                profile = valid && rowsMatch(targets) && LowPower::Standby::recognized(mask, msMask);
                OSSafeReleaseNULL(targets);
                OSSafeReleaseNULL(result);
            }
            IOMemoryDescriptor *desc = IOMemoryDescriptor::withAddressRange(counter.address, sizeof(uint32_t),
                kIODirectionIn | kIOMemoryMapperNone, nullptr);
            if (desc) {
                counterMap = desc->map(kIOMapInhibitCache | kIOMapReadOnly);
                desc->release();
            }
            if (counterMap) setProperty("Anathema LPIT Hz", counter.hz, 64);
        }
        // Descriptor compatibility alone does not authorize any _DSM writes.
        setProperty("Anathema standby profile matched", profile && counterMap);
        registerService();
        return true;
    }

    // Sample on a registry read. A periodic timer would perturb the measurement.
    bool serializeProperties(OSSerialize *s) const override {
        if (counterMap) {
            uint32_t ticks = *(volatile const uint32_t *)counterMap->getVirtualAddress();
            const_cast<AnathemaLowPower *>(this)->setProperty("Anathema LPIT ticks", ticks, 32);
        }
        return IOService::serializeProperties(s);
    }
    void free() override {
        OSSafeReleaseNULL(counterMap);
        IOService::free();
    }
};
OSDefineMetaClassAndStructors(AnathemaLowPower, IOService)
