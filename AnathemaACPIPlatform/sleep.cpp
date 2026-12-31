// System sleep: ACPI S3 (suspend to RAM), the wake sources and the RTC alarm. Copyright Anathema.
//
// What XNU expects of the platform driver (iokit/Kernel/IOCPU.cpp, osfmk/i386/acpi.c in Apple's published source):
// IOCPUSleepKernel calls haltCPU() on every other CPU and takes it off line itself, then haltCPU() on the boot CPU.
// That call is the sleep: it returns once the machine is awake again. acpi_sleep_kernel saves the CPU, calls back with
// interrupts off for the registers to be written, and returns after the firmware jumped to acpi_install_wake_handler's
// address. The kernel restores the CPU, its local APIC, MTRRs and time base; everything else of the platform is ours.
#include "anacpi.h"
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
#include "acevents.h"
void kprintf(const char *, ...);
typedef void (*acpi_sleep_callback)(void *refcon);
void acpi_sleep_kernel(acpi_sleep_callback func, void *refcon);
}

#include "wake_route.h"

// Inspect only the P1 firmware we have checked. These calls do not set up
// GPEs, change wake masks, switch power resources or invoke _DSW/_PSW.
static bool p1Firmware() {
    ACPI_TABLE_HEADER *table = nullptr;
    if (!(AcpiGbl_FADT.Flags & ACPI_FADT_LOW_POWER_S0) ||
        ACPI_FAILURE(AcpiGetTable((char *)"LPIT", 1, &table))) return false;
    bool match = table->Length >= sizeof(*table) && !memcmp(table->OemId, "LENOVO", 6) &&
                 !memcmp(table->OemTableId, "TP-N48  ", 8);
    AcpiPutTable(table);
    return match;
}

static UINT64 integerValue(ACPI_HANDLE dev, const char *method) {
    ACPI_OBJECT result;
    ACPI_BUFFER out = {sizeof(result), &result};
    return ACPI_SUCCESS(AcpiEvaluateObjectTyped(dev, (char *)method, nullptr, &out, ACPI_TYPE_INTEGER)) ?
           result.Integer.Value : ACPI_UINT64_MAX;
}

static void inspectRoute(AnathemaPlatform *platform, const char *key, const char *path, UINT32 adr) {
    ACPI_HANDLE dev, method;
    bool lid = !adr;
    if (ACPI_FAILURE(AcpiGetHandle(nullptr, (char *)path, &dev)) ||
        (lid ? ACPI_FAILURE(AcpiGetHandle(dev, (char *)"_LID", &method)) : integerValue(dev, "_ADR") != adr)) {
        platform->setProperty(key, "device unavailable");
        return;
    }
    ACPI_BUFFER out = {ACPI_ALLOCATE_BUFFER, nullptr};
    ACPI_STATUS status = AcpiEvaluateObjectTyped(dev, (char *)"_PRW", nullptr, &out, ACPI_TYPE_PACKAGE);
    if (ACPI_FAILURE(status)) {
        platform->setProperty(key, AcpiFormatException(status));
        return;
    }
    AnWakeRoute route;
    bool valid = anWakeRoute((ACPI_OBJECT *)out.Pointer, route);
    AcpiOsFree(out.Pointer);
    if (!valid) {
        platform->setProperty(key, "unsupported _PRW");
        return;
    }
    // The host controller at 14.0 depends on a named EC resource even
    // when the PCI function supports wake from D3.
    ACPI_HANDLE pubs = nullptr;
    bool usesPubs = route.resource &&
        ACPI_SUCCESS(AcpiGetHandle(nullptr, (char *)"\\_SB.PC00.LPCB.EC.PUBS", &pubs)) && route.resource == pubs;
    bool psw = ACPI_SUCCESS(AcpiGetHandle(dev, (char *)"_PSW", &method));
    bool dsw = ACPI_SUCCESS(AcpiGetHandle(dev, (char *)"_DSW", &method));
    ACPI_EVENT_STATUS flags = 0;
    bool sampled = ACPI_SUCCESS(AcpiGetGpeStatus(nullptr, route.gpe, &flags));
    bool events = platform->getProperty("AnathemaACPIEvents") == kOSBooleanTrue;
    // The TCSS controller can expose D3cold and a shared _PR3 resource.
    // Preserve the distinction without running either controller's _PS3.
    UINT64 s0w = lid ? 0 : integerValue(dev, "_S0W");
    bool pr3 = ACPI_SUCCESS(AcpiGetHandle(dev, (char *)"_PR3", &method));
    char text[192];
    snprintf(text, sizeof(text), "GPE %u S%u resource %s PSW %u DSW %u S0W %s PR3 %u flags %s0x%x events %u runtime %u",
             (unsigned)route.gpe, (unsigned)route.deepest, usesPubs ? "PUBS" : route.resource ? "other" : "none",
             (unsigned)psw, (unsigned)dsw, lid ? "n/a" : s0w == 3 ? "3" : s0w == 4 ? "4" : "unknown",
             (unsigned)pr3,
             sampled ? "" : "unavailable/", (unsigned)flags, (unsigned)events,
             (unsigned)(sampled && anRuntimeGpe(events, flags)));
    platform->setProperty(key, text);
}

static ACPI_HANDLE usbNode(const char *path) {
    ACPI_HANDLE handle = nullptr;
    return ACPI_SUCCESS(AcpiGetHandle(nullptr, (char *)path, &handle)) ? handle : nullptr;
}

static unsigned usbList(ACPI_HANDLE dev, const char *name, const AnUsbResources &resources) {
    ACPI_BUFFER out = {ACPI_ALLOCATE_BUFFER, nullptr};
    ACPI_STATUS status = AcpiEvaluateObjectTyped(dev, (char *)name, nullptr, &out, ACPI_TYPE_PACKAGE);
    unsigned mask = ACPI_SUCCESS(status) ? resources.decode((ACPI_OBJECT *)out.Pointer) : 0;
    if (out.Pointer) AcpiOsFree(out.Pointer);
    return mask;
}

static const char *resourceState(ACPI_HANDLE handle) {
    if (!handle) return "unknown";
    UINT64 state = integerValue(handle, "_STA");
    return state == 1 ? "on" : state == 0 ? "off" : "unknown";
}

void AnathemaPlatform::inspectUsbResources(void *ec) {
    int trace = 0;
    if (!PE_parse_boot_argn("anusbtrace", &trace, sizeof(trace)) || trace != 1 ||
        !ec || !p1Firmware() || usbNode("\\_SB.PC00.LPCB.EC") != ec) return;
    AnUsbResources resources = {
        usbNode("\\_SB.PC00.LPCB.EC.PUBS"), usbNode("\\_SB.PC00.D3C"),
        usbNode("\\_SB.PC00.TBT0"), usbNode("\\_SB.PC00.TBT1")
    };
    // PUBS._STA reads an EC bit. Avoid the direct port fallback if _REG
    // did not connect the region. D3C._STA only reports a firmware latch.
    const char *hub = integerValue(nullptr, "\\H8DR") == 1 ? resourceState(resources.pubs) : "unknown";
    setProperty("Anathema USB PUBS at EC attach", hub);
    setProperty("Anathema USB D3C latch at EC attach", resourceState(resources.d3c));
    static const char *const devices[] = {"XHCI", "TXHC", "TDM0", "TDM1", "TRP0", "TRP1", "TRP2", "TRP3"};
    for (const char *name : devices) {
        char path[32], key[48], value[48];
        snprintf(path, sizeof(path), "\\_SB.PC00.%s", name);
        snprintf(key, sizeof(key), "Anathema USB %s resources", name);
        ACPI_HANDLE dev = nullptr;
        ACPI_STATUS found = AcpiGetHandle(nullptr, path, &dev);
        if (ACPI_FAILURE(found) || !dev) {
            setProperty(key, found == AE_NOT_FOUND ? "absent" : "unknown");
            continue;
        }
        ACPI_HANDLE pr3;
        ACPI_STATUS status = AcpiGetHandle(dev, (char *)"_PR3", &pr3);
        unsigned d0 = usbList(dev, "_PR0", resources);
        if (status == AE_NOT_FOUND) snprintf(value, sizeof(value), "PR0 %u PR3 absent", d0);
        else snprintf(value, sizeof(value), "PR0 %u PR3 %u", d0,
                      ACPI_SUCCESS(status) ? usbList(dev, "_PR3", resources) : 0);
        setProperty(key, value);
    }
}

// ---- wake sources: the devices with a _PRW that can end S3 ----

struct WakeDevice {
    ACPI_HANDLE device, gpeBlock;
    UINT32 gpe;
    char name[5];
    bool enabled;
};
enum { kMaxWakeDevices = 48 };
static WakeDevice gWake[kMaxWakeDevices];
static unsigned gWakeCount;

// The user's own switches always wake the machine: lid, power and sleep button, and a PS/2 keyboard. Anything else
// (USB, network, PCI ports) is left to its driver, through setDeviceWakeEnable: a source nobody asked for ends a
// sleep at once on many boards.
static bool wakesByDefault(ACPI_DEVICE_INFO *info) {
    static const char *const ids[] = { "PNP0C0C", "PNP0C0D", "PNP0C0E", "PNP0303", "PNP030B", "PNP0320" };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        if ((info->Valid & ACPI_VALID_HID) && !strcmp(info->HardwareId.String, ids[i])) return true;
        if (info->Valid & ACPI_VALID_CID)
            for (UINT32 c = 0; c < info->CompatibleIdList.Count; c++)
                if (!strcmp(info->CompatibleIdList.Ids[c].String, ids[i])) return true;
    }
    return false;
}

static void setWake(WakeDevice *w, bool enable) {
    if (w->enabled == enable) return;
    if (ACPI_SUCCESS(AcpiSetGpeWakeMask(w->gpeBlock, w->gpe, enable ? ACPI_GPE_ENABLE : ACPI_GPE_DISABLE))) w->enabled = enable;
}

static ACPI_STATUS addWakeDevice(ACPI_HANDLE device, UINT32, void *events, void **) {
    ACPI_BUFFER out = { ACPI_ALLOCATE_BUFFER, NULL };
    if (gWakeCount >= kMaxWakeDevices || ACPI_FAILURE(AcpiEvaluateObject(device, (char *)"_PRW", NULL, &out))) return AE_OK;
    ACPI_OBJECT *p = (ACPI_OBJECT *)out.Pointer;
    if (p && p->Type == ACPI_TYPE_PACKAGE && p->Package.Count >= 2 && p->Package.Elements[1].Type == ACPI_TYPE_INTEGER &&
        p->Package.Elements[1].Integer.Value >= ACPI_STATE_S3) {
        WakeDevice w = { device, NULL, 0, { 0 }, false };
        ACPI_OBJECT *e = &p->Package.Elements[0];
        bool ok = false;
        if (e->Type == ACPI_TYPE_INTEGER) {
            w.gpe = (UINT32)e->Integer.Value; ok = true;
        } else if (e->Type == ACPI_TYPE_PACKAGE && e->Package.Count == 2 &&       // a GPE block device and an index
                   e->Package.Elements[0].Type == ACPI_TYPE_LOCAL_REFERENCE && e->Package.Elements[1].Type == ACPI_TYPE_INTEGER) {
            w.gpeBlock = e->Package.Elements[0].Reference.Handle; w.gpe = (UINT32)e->Package.Elements[1].Integer.Value; ok = true;
        }
        ACPI_DEVICE_INFO *info;
        if (ok && ACPI_SUCCESS(AcpiGetObjectInfo(device, &info))) {
            memcpy(w.name, &info->Name, 4);
            if (ACPI_SUCCESS(AcpiSetupGpeForWake(device, w.gpeBlock, w.gpe))) {
                if (wakesByDefault(info)) setWake(&w, true);
                // ACPICA has just turned it off for the time the machine runs, when a lid still has to report
                if (events && anacpiGPERuns(info)) AcpiEnableGpe(w.gpeBlock, w.gpe);
                gWake[gWakeCount++] = w;
            }
            ACPI_FREE(info);
        }
    }
    if (out.Pointer) AcpiOsFree(out.Pointer);
    return AE_OK;
}

IOReturn AnathemaPlatform::setDeviceWakeEnable(IOACPIPlatformDevice *device, bool enable) {
    for (unsigned i = 0; i < gWakeCount; i++)
        if (gWake[i].device == (ACPI_HANDLE)device->getDeviceHandle()) {
            setWake(&gWake[i], enable);
            return gWake[i].enabled == enable ? kIOReturnSuccess : kIOReturnError;
        }
    return kIOReturnUnsupported;
}

// _DSW (or the older _PSW): tells the device's own AML that it is to wake the machine, or no longer
static void armDevices(bool arm) {
    for (unsigned i = 0; i < gWakeCount; i++) {
        if (!gWake[i].enabled) continue;
        ACPI_OBJECT in[3];
        in[0].Type = in[1].Type = in[2].Type = ACPI_TYPE_INTEGER;
        in[0].Integer.Value = arm; in[1].Integer.Value = arm ? ACPI_STATE_S3 : ACPI_STATE_S0; in[2].Integer.Value = 0;
        ACPI_OBJECT_LIST args = { 3, in };
        if (AcpiEvaluateObject(gWake[i].device, (char *)"_DSW", &args, NULL) == AE_NOT_FOUND) {
            args.Count = 1;
            AcpiEvaluateObject(gWake[i].device, (char *)"_PSW", &args, NULL);
        }
    }
}

// ---- alarms: the root domain hands each kind over as a PM setting ----

struct Alarm { const char *setting, *wakeType; bool relative; long at; };    // at: UTC seconds, or seconds from sleep
static Alarm gAlarms[] = {      // the wake types are IOPMrootDomain.cpp's: User and Alarm light the display, the others do not
    { "WakeByCalendarDate",          "Alarm",        false, 0 },
    { "WakeRelativeToSleep",         "Alarm",        true,  0 },
    { "MaintenanceWakeCalendarDate", "Maintenance",  false, 0 },
    { "SleepServiceWakeCalendarKey", "SleepService", false, 0 },
};
enum { kAlarms = sizeof(gAlarms) / sizeof(gAlarms[0]) };
static OSObject *gAlarmHandle;

static IOReturn alarmSet(OSObject *, const OSSymbol *type, OSObject *value, uintptr_t) {
    for (int i = 0; i < kAlarms; i++) {
        if (!type->isEqualTo(gAlarms[i].setting)) continue;
        long at = 0;
        if (gAlarms[i].relative) {
            OSNumber *n = OSDynamicCast(OSNumber, value);
            if (!n) return kIOReturnBadArgument;
            at = n->unsigned32BitValue();
        } else {
            OSData *d = OSDynamicCast(OSData, value);
            if (!d || d->getLength() < sizeof(IOPMCalendarStruct)) return kIOReturnBadArgument;
            const IOPMCalendarStruct *c = (const IOPMCalendarStruct *)d->getBytesNoCopy();
            if (c->year) at = anacpiSeconds(c->year, c->month, c->day, c->hour, c->minute, c->second);
        }
        gAlarms[i].at = at;
        return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

// the earliest alarm, written to the RTC. Returns its index, or -1.
static int armAlarm(AnathemaPlatform *platform) {
    long now = platform->getGMTTimeOfDay(), best = 0;
    int which = -1;
    for (int i = 0; i < kAlarms; i++) {
        if (!gAlarms[i].at) continue;
        long at = gAlarms[i].relative ? now + gAlarms[i].at : gAlarms[i].at;
        if (at <= now + 1) {
            if (at < now - 1) continue;
            at = now + 2;               // due while we were going to sleep: wake at once, the clock has a 1 s step
        }
        if (which < 0 || at < best) { best = at; which = i; }
    }
    if (which >= 0 && !anacpiSetAlarm(best, now, AcpiGbl_FADT.DayAlarm, AcpiGbl_FADT.MonthAlarm)) {
        kprintf("AnathemaACPI: the alarm in %ld s is further away than this RTC can hold\n", best - now);
        which = -1;
    }
    if (which >= 0) kprintf("AnathemaACPI: %s alarm in %ld s\n", gAlarms[which].setting, best - now);
    return which;
}

// ---- PCI interrupt links: the chipset forgets the routing _SRS set ----

struct Link { ACPI_HANDLE handle; ACPI_BUFFER saved; };
static Link gLinks[16];
static unsigned gLinkCount;

void anacpiUsesLink(void *handle) {
    for (unsigned i = 0; i < gLinkCount; i++) if (gLinks[i].handle == handle) return;
    if (gLinkCount < 16) gLinks[gLinkCount++].handle = handle;
}
static void saveLinks() {
    for (unsigned i = 0; i < gLinkCount; i++) {
        gLinks[i].saved.Length = ACPI_ALLOCATE_BUFFER; gLinks[i].saved.Pointer = NULL;
        if (ACPI_FAILURE(AcpiGetCurrentResources(gLinks[i].handle, &gLinks[i].saved))) gLinks[i].saved.Pointer = NULL;
    }
}
static void restoreLinks() {
    for (unsigned i = 0; i < gLinkCount; i++) {
        if (!gLinks[i].saved.Pointer) continue;
        AcpiSetCurrentResources(gLinks[i].handle, &gLinks[i].saved);
        AcpiOsFree(gLinks[i].saved.Pointer);
        gLinks[i].saved.Pointer = NULL;
    }
}

// ---- the sleep itself ----

static bool gCanSleep;

void AnathemaPlatform::startSleep(void) {
    UINT8 a, b;
    // PM1 control in memory space would need a mapping made with interrupts off (AcpiOsReadMemory): not attempted
    bool ports = AcpiGbl_FADT.XPm1aControlBlock.SpaceId == ACPI_ADR_SPACE_SYSTEM_IO || AcpiGbl_FADT.Pm1aControlBlock;
    // An _S3 name in the AML may be inside a conditional that never ran.
    // Keep the evaluated result available after the early kernel log rotates.
    const char *status;
    bool machine = false;
    if (AcpiGbl_ReducedHardware) status = "hardware-reduced ACPI";
    else if (!ports) status = "no PM1 control port";
    else if (!AcpiGbl_FACS) status = "no FACS";
    else {
        ACPI_STATUS result = AcpiGetSleepTypeData(ACPI_STATE_S3, &a, &b);
        machine = ACPI_SUCCESS(result);
        status = AcpiFormatException(result);
    }
    gCanSleep = machine && anacpiHasS3Block();
    setProperty("AnathemaACPI S3 firmware", status);
    setProperty("AnathemaACPI S3 prepared", gCanSleep);
    setProperty("AnathemaACPI low power S0", (AcpiGbl_FADT.Flags & ACPI_FADT_LOW_POWER_S0) != 0);
    IOLog("AnathemaACPI: S3 firmware %s, platform prepared %u\n", status, (unsigned)gCanSleep);
    if (!machine && p1Firmware()) {
        inspectRoute(this, "Anathema S0 lid", "\\_SB.LID", 0);
        inspectRoute(this, "Anathema S0 XHCI", "\\_SB.PC00.XHCI", 0x140000);
        inspectRoute(this, "Anathema S0 TXHC", "\\_SB.PC00.TXHC", 0x0d0000);
    }
    if (!gCanSleep) { IOLog("AnathemaACPI: no sleep, %s\n", machine ? "the loader has not prepared it" : "no S3 on this machine"); return; }
    AcpiGetDevices(NULL, addWakeDevice, getProperty("AnathemaACPIEvents"), NULL);      // set by startEvents
    for (unsigned i = 0; i < gWakeCount; i++)
        IOLog("AnathemaACPI: %s can wake the machine (GPE 0x%x)%s\n", gWake[i].name, (unsigned)gWake[i].gpe, gWake[i].enabled ? ", enabled" : "");
    const OSSymbol *settings[kAlarms + 1];
    for (int i = 0; i < kAlarms; i++) settings[i] = OSSymbol::withCString(gAlarms[i].setting);
    settings[kAlarms] = NULL;
    getPMRootDomain()->registerPMSettingController(settings, alarmSet, this, 0, &gAlarmHandle);
    for (int i = 0; i < kAlarms; i++) settings[i]->release();
}

bool anacpiCanSleep(void) { return gCanSleep; }

static bool gAlarmArmed;
static void enterS3(void *) {       // interrupts are off and stay off
    if (gAlarmArmed) {
        AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_STATUS, ACPI_CLEAR_STATUS);
        AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_ENABLE, ACPI_ENABLE_EVENT);
    }
    ACPI_STATUS s = AcpiEnterSleepState(ACPI_STATE_S3);
    kprintf("AnathemaACPI: still awake after the S3 request: %s\n", AcpiFormatException(s));
}

void AnathemaPlatform::sleepMachine(void) {
    static unsigned cycle;
    cycle++;
    IOPMrootDomain *root = getPMRootDomain();
    root->setProperty("Wake Type", "");
    root->setProperty("Wake Reason", "");

    armDevices(true);
    saveLinks();
    uint64_t vector = gCanSleep ? anacpiWakeVector() : 0;
    ACPI_STATUS s = vector ? AcpiEnterSleepStatePrep(ACPI_STATE_S3) : AE_NOT_FOUND;     // _PTS
    if (ACPI_FAILURE(s)) {
        kprintf("AnathemaACPI: cannot sleep: %s\n", AcpiFormatException(s));
        restoreLinks(); armDevices(false);
        return;
    }
    int alarm = armAlarm(this);
    gAlarmArmed = alarm >= 0;
    kprintf("AnathemaACPI: sleep %u, entering S3\n", cycle);

    boolean_t interrupts = ml_set_interrupts_enabled(FALSE);
    if (ioapic) ioapic->save();
    AcpiSetFirmwareWakingVector(vector, 0);
    acpi_sleep_kernel(enterS3, NULL);

    // awake: same CPU, same stack, interrupts off, the chipset as the firmware left it
    AcpiSetFirmwareWakingVector(0, 0);
    AcpiEnable();                   // SCI_EN is the firmware's to set on an S3 resume, and not all do
    UINT32 pm1 = 0;
    AcpiHwRegisterRead(ACPI_REGISTER_PM1_STATUS, &pm1);
    const char *gpeName = NULL;
    for (unsigned i = 0; i < gWakeCount && !gpeName; i++) {
        ACPI_EVENT_STATUS es = 0;
        if (gWake[i].enabled && ACPI_SUCCESS(AcpiGetGpeStatus(gWake[i].gpeBlock, gWake[i].gpe, &es)) && (es & ACPI_EVENT_FLAG_STATUS_SET))
            gpeName = gWake[i].name;
    }
    AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_ENABLE, ACPI_DISABLE_EVENT);
    bool rtcFired = anacpiClearAlarm();
    AcpiLeaveSleepStatePrep(ACPI_STATE_S3);
    anacpiMaskPIC();
    if (ioapic) ioapic->restore();
    ml_set_interrupts_enabled(interrupts);

    AcpiLeaveSleepState(ACPI_STATE_S3);     // _WAK, the run-time GPEs, the power button
    restoreLinks();
    armDevices(false);

    // The root domain reads these next. Without a type it takes the wake for one of its own and leaves the display off
    // (a dark wake), so everything that is not a timer counts as the user.
    bool byAlarm = alarm >= 0 && ((pm1 & ACPI_BITMASK_RT_CLOCK_STATUS) || rtcFired) && !gpeName;
    const char *reason = byAlarm ? "RTC" : gpeName ? gpeName : (pm1 & ACPI_BITMASK_POWER_BUTTON_STATUS) ? "PWRB"
                       : (pm1 & ACPI_BITMASK_SLEEP_BUTTON_STATUS) ? "SLPB" : "unknown";
    const char *type = byAlarm ? gAlarms[alarm].wakeType : "User";
    if (byAlarm) gAlarms[alarm].at = 0;
    for (int i = 0; i < kAlarms; i++) if (gAlarms[i].relative) gAlarms[i].at = 0;      // good for one sleep
    root->setProperty("Wake Type", type);
    root->setProperty("Wake Reason", reason);
    kprintf("AnathemaACPI: sleep %u, awake: %s (%s), PM1 status 0x%x\n", cycle, reason, type, (unsigned)pm1);
}
