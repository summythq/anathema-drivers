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
    // Keep the numeric fields in range when testing each type check.
    a[0].Integer.Value = 255;
    a[1].Integer.Value = 5;
    assert(anWakeRoute(&p, r) && r.gpe == 255 && r.deepest == 5);
    a[0].Integer.Value = 256;
    assert(!anWakeRoute(&p, r));
    a[0].Integer.Value = 23;
    a[0].Type = ACPI_TYPE_PACKAGE;
    assert(!anWakeRoute(&p, r));
    a[0].Type = ACPI_TYPE_INTEGER;
    a[1].Type = ACPI_TYPE_STRING;
    assert(!anWakeRoute(&p, r));
    a[1].Type = ACPI_TYPE_INTEGER;
    a[0].Integer.Value = 109;
    a[1].Integer.Value = 3;
    p.Package.Count = 3;
    assert(!anWakeRoute(&p, r));
    a[2].Type = ACPI_TYPE_LOCAL_REFERENCE;
    a[2].Reference.ActualType = ACPI_TYPE_POWER;
    assert(!anWakeRoute(&p, r));
    a[2].Reference.Handle = &p;
    assert(anWakeRoute(&p, r) && r.resource == &p && r.gpe == 109 && r.deepest == 3);
    a[2].Type = ACPI_TYPE_INTEGER;
    assert(!anWakeRoute(&p, r) && !r.resource);
    a[2].Type = ACPI_TYPE_LOCAL_REFERENCE;
    a[2].Reference.ActualType = ACPI_TYPE_DEVICE;
    assert(!anWakeRoute(&p, r) && !r.resource);
    a[2].Reference.ActualType = ACPI_TYPE_POWER;
    p.Package.Count = 4;
    assert(!anWakeRoute(&p, r));
    p.Package.Count = 2;
    a[1].Integer.Value = 6;
    assert(!anWakeRoute(&p, r));
    a[1].Integer.Value = 3;
    a[0].Integer.Value = 0x100000017ULL;
    assert(!anWakeRoute(&p, r));
    a[0].Integer.Value = 23;
    p.Package.Elements = nullptr;
    assert(!anWakeRoute(&p, r) && !anWakeRoute(nullptr, r));

    unsigned live = ACPI_EVENT_FLAG_HAS_HANDLER | ACPI_EVENT_FLAG_ENABLED | ACPI_EVENT_FLAG_ENABLE_SET;
    assert(anRuntimeGpe(true, live) && !anRuntimeGpe(false, live));
    assert(!anRuntimeGpe(true, live | ACPI_EVENT_FLAG_MASKED));
    assert(!anRuntimeGpe(true, live & ~ACPI_EVENT_FLAG_ENABLE_SET));
    assert(!anRuntimeGpe(true, live & ~ACPI_EVENT_FLAG_HAS_HANDLER));
    assert(!anRuntimeGpe(true, ACPI_EVENT_FLAG_WAKE_ENABLED | ACPI_EVENT_FLAG_STATUS_SET));
    puts("p1 wake routes: ok");
}
