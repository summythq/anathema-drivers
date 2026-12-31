#pragma once
#include <stddef.h>
#include <stdint.h>

namespace LowPower {
// The P1 power engine returns a single constraint for all modes (0xff).
// Keep the optional function field verbatim, separate from device power.
static inline const char *target(uint64_t group, uint64_t mode, uint64_t state,
                                 bool hasFunction, uint64_t function) {
    if (group || mode != 0xff) return nullptr;
    if (hasFunction) return !state && function == 0x81 ? "D0/0x81" : nullptr;
    return state == 0 ? "D0" : state == 2 ? "D2" : state == 3 ? "D3" : nullptr;
}

static inline bool devicePath(const char *path, size_t n) {
    if (!path || n < 6 || n > 64 || __builtin_memcmp(path, "\\_SB.", 5)) return false;
    size_t segment = 0;
    for (size_t i = 5; i < n; ++i) {
        char c = path[i];
        if (c == '.') {
            if (!segment) return false;
            segment = 0;
        } else {
            if (c != '_' && !(c >= 'A' && c <= 'Z') && !(segment && c >= '0' && c <= '9')) return false;
            if (++segment > 4) return false;
        }
    }
    return segment != 0;
}

// PEPD identifiers are not necessarily resolvable ACPI paths. The P1
// concatenates "PR0" and an integer for CPUs 0-9. ACPICA converts it
// to 16 hex digits. Preserve the original spelling for diagnostics.
// The modem selector is a USB hardware ID pattern, not an AML name.
static inline bool deviceDescriptor(const char *path, size_t n) {
    if (devicePath(path, n)) return true;
    if (!path) return false;
    constexpr char cpu[] = "\\_SB.PR0" "000000000000000";
    constexpr char modem[] = "USB\\VID_8087&PID_0AC9&MI*";
    if (n == sizeof(cpu) && !__builtin_memcmp(path, cpu, n - 1))
        return path[n - 1] >= '0' && path[n - 1] <= '9';
    return n == sizeof(modem) - 1 && !__builtin_memcmp(path, modem, n);
}
}
