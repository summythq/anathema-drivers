#pragma once

// Decode the fixed-block form used by this P1. A GPE-block package cannot
// be interpreted as a global GPE number. Keep the actual resource handle:
// the platform expert's OSObject conversion loses namespace references.
struct AnWakeRoute {
    UINT32 gpe, deepest;
    ACPI_HANDLE resource;
};

// The P1 TCSS controller, DMA engines and root ports can reference the
// same power resource in different orders. Match namespace handles,
// not the four-character leaf name or the size of the package.
struct AnUsbResources {
    enum { Pubs = 1, D3C = 2, Tbt0 = 4, Tbt1 = 8 };
    ACPI_HANDLE pubs, d3c, tbt0, tbt1;

    // Zero means unrecognized. Never treat it as an empty dependency set.
    unsigned decode(const ACPI_OBJECT *list) const {
        if (!list || list->Type != ACPI_TYPE_PACKAGE || !list->Package.Elements ||
            !list->Package.Count || list->Package.Count > 4) return 0;
        unsigned mask = 0;
        for (UINT32 i = 0; i < list->Package.Count; ++i) {
            const auto &ref = list->Package.Elements[i];
            if (ref.Type != ACPI_TYPE_LOCAL_REFERENCE || ref.Reference.ActualType != ACPI_TYPE_POWER ||
                !ref.Reference.Handle) return 0;
            auto handle = ref.Reference.Handle;
            unsigned bit = handle == pubs ? Pubs : handle == d3c ? D3C :
                           handle == tbt0 ? Tbt0 : handle == tbt1 ? Tbt1 : 0;
            if (!bit || (mask & bit)) return 0;
            mask |= bit;
        }
        return mask;
    }
};

static inline bool anWakeRoute(const ACPI_OBJECT *prw, AnWakeRoute &out) {
    out = {};
    if (!prw || prw->Type != ACPI_TYPE_PACKAGE ||
        (prw->Package.Count != 2 && prw->Package.Count != 3)) return false;
    const ACPI_OBJECT *e = prw->Package.Elements;
    if (!e || e[0].Type != ACPI_TYPE_INTEGER || e[0].Integer.Value > 255 ||
        e[1].Type != ACPI_TYPE_INTEGER || e[1].Integer.Value > ACPI_STATE_S5) return false;
    ACPI_HANDLE resource = nullptr;
    if (prw->Package.Count == 3) {
        if (e[2].Type != ACPI_TYPE_LOCAL_REFERENCE || e[2].Reference.ActualType != ACPI_TYPE_POWER ||
            !e[2].Reference.Handle) return false;
        resource = e[2].Reference.Handle;
    }
    out = {(UINT32)e[0].Integer.Value, (UINT32)e[1].Integer.Value, resource};
    return true;
}

// Runtime dispatch is distinct from a wake mask and from a latched edge.
// A positive result still needs a real SCI and a matching device Notify.
static inline bool anRuntimeGpe(bool events, ACPI_EVENT_STATUS status) {
    const unsigned need = ACPI_EVENT_FLAG_HAS_HANDLER | ACPI_EVENT_FLAG_ENABLED | ACPI_EVENT_FLAG_ENABLE_SET;
    return events && (status & need) == need && !(status & ACPI_EVENT_FLAG_MASKED);
}
