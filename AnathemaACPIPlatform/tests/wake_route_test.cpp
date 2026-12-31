#include <cassert>
#include <cstdio>
// Test the driver's actual object ABI on both host platforms. The vendored
// ACPICA subset contains only the XNU configuration, no Linux headers.
#include "platform/acgcc.h"
#include "platform/acmacosx.h"
#define ACPI_SYSTEM_XFACE
#include "actypes.h"
#include "../wake_route.h"

int main() {
    ACPI_OBJECT p{}, a[4]{};
    p.Type = ACPI_TYPE_PACKAGE;
    p.Package.Elements = a;
    p.Package.Count = 2;
    a[0].Type = a[1].Type = ACPI_TYPE_INTEGER;
    a[0].Integer.Value = 23;
    a[1].Integer.Value = 4;
    AnWakeRoute r;
    assert(anWakeRoute(&p, r) && r.gpe == 23 && r.deepest == 4 && !r.resource);
    a[0].Integer.Value = 109;
    a[1].Integer.Value = 3;
    p.Package.Count = 3;
    assert(!anWakeRoute(&p, r));
    a[2].Type = ACPI_TYPE_LOCAL_REFERENCE;
    a[2].Reference.ActualType = ACPI_TYPE_POWER;
    assert(!anWakeRoute(&p, r));
    a[2].Reference.Handle = &p;
    assert(anWakeRoute(&p, r) && r.resource == &p && r.gpe == 109 && r.deepest == 3);
    a[2].Reference.ActualType = ACPI_TYPE_DEVICE;
    assert(!anWakeRoute(&p, r) && !r.resource);
    p.Package.Count = 4;
    assert(!anWakeRoute(&p, r));
    p.Package.Count = 2;
    a[1].Integer.Value = 6;
    assert(!anWakeRoute(&p, r));
    a[1].Integer.Value = 3;
    a[0].Integer.Value = 0x100000017ULL;
    assert(!anWakeRoute(&p, r));
    a[0].Type = ACPI_TYPE_PACKAGE;
    assert(!anWakeRoute(&p, r));
    p.Package.Elements = nullptr;
    assert(!anWakeRoute(&p, r) && !anWakeRoute(nullptr, r));

    // Resource lists must retain every dependency or fail as a whole.
    int ids[5]{};
    AnUsbResources usb{ids, ids + 1, ids + 2, ids + 3};
    assert(!usb.decode(nullptr) && !usb.decode(&p));
    p.Package.Elements = a;
    for (unsigned i = 0; i < 4; ++i) {
        a[i].Type = ACPI_TYPE_LOCAL_REFERENCE;
        a[i].Reference.ActualType = ACPI_TYPE_POWER;
        a[i].Reference.Handle = ids + i;
    }
    p.Package.Count = 1;
    assert(usb.decode(&p) == AnUsbResources::Pubs);
    p.Package.Elements = a + 1;
    assert(usb.decode(&p) == AnUsbResources::D3C);
    p.Package.Count = 2;
    assert(usb.decode(&p) == (AnUsbResources::D3C | AnUsbResources::Tbt0));
    a[2].Reference.Handle = ids + 3;
    assert(usb.decode(&p) == (AnUsbResources::D3C | AnUsbResources::Tbt1));
    a[2].Reference.Handle = ids + 1;
    assert(!usb.decode(&p));
    a[2].Reference.Handle = ids + 4;
    assert(!usb.decode(&p));
    a[2].Reference.Handle = nullptr;
    assert(!usb.decode(&p));
    a[2].Reference.Handle = ids + 2;
    a[2].Reference.ActualType = ACPI_TYPE_DEVICE;
    assert(!usb.decode(&p));
    a[2].Type = ACPI_TYPE_INTEGER;
    assert(!usb.decode(&p));
    p.Package.Count = 5;
    assert(!usb.decode(&p));

    unsigned live = ACPI_EVENT_FLAG_HAS_HANDLER | ACPI_EVENT_FLAG_ENABLED | ACPI_EVENT_FLAG_ENABLE_SET;
    assert(anRuntimeGpe(true, live) && !anRuntimeGpe(false, live));
    assert(!anRuntimeGpe(true, live | ACPI_EVENT_FLAG_MASKED));
    assert(!anRuntimeGpe(true, live & ~ACPI_EVENT_FLAG_ENABLE_SET));
    assert(!anRuntimeGpe(true, live & ~ACPI_EVENT_FLAG_HAS_HANDLER));
    assert(!anRuntimeGpe(true, ACPI_EVENT_FLAG_WAKE_ENABLED | ACPI_EVENT_FLAG_STATUS_SET));
    puts("p1 wake routes: ok");
}
