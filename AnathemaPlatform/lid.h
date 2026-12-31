// The polling work loop owns this state. Keep a bad EC read or one noisy
// sample from turning into a clamshell sleep or user wake notification.
#pragma once
#include <stdint.h>

struct LidState {
    enum Change { None, Confirm, Initial, Closed, Opened, Refresh, Invalid };
    int stable = -1, pending = -1;
    unsigned closes = 0, opens = 0, errors = 0;
    bool refresh = false;

    Change sample(bool valid, uint64_t open, bool resumed = false) {
        if (resumed) {
            pending = -1;
            refresh = true;
        }
        if (!valid || open > 1) {
            pending = -1;
            ++errors;
            return Invalid;
        }
        int closed = open == 0;
        if (closed == stable && !refresh) {
            pending = -1;
            return None;
        }
        if (closed != pending) {
            pending = closed;
            return Confirm;
        }
        int previous = stable;
        stable = closed;
        pending = -1;
        refresh = false;
        if (previous < 0) return Initial;
        if (previous == stable) return Refresh;
        if (closed) { ++closes; return Closed; }
        ++opens;
        return Opened;
    }
};

// EmbeddedControl uses a one-byte address. A request cannot wrap to address 0.
static inline bool ecTransferFits(uint64_t address, uint32_t width) {
    return width && width <= 64 && address <= 256u - (width + 7) / 8;
}
