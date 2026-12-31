// P1 Gen 7 PEPD sequencing. Caller owns power transitions and serializes
// transactions. These are system notifications, never display-doze hooks.
#pragma once
#include <stdint.h>

namespace LowPower {
struct Standby {
    enum Interface { Intel, Microsoft };
    struct Pair { Interface interface; unsigned enter, exit; };
    static constexpr Pair steps[] = {{Intel, 3, 4}, {Microsoft, 7, 8}, {Intel, 5, 6}};

    // Both the interface and the exit function have to be advertised before
    // the first call. Unknown masks may advertise overlapping operations.
    static bool recognized(uint64_t intel, uint64_t microsoft) {
        return intel == 0x7f && microsoft == 0x181;
    }

    // Check every active constraint. Counting 46 rows would also accept
    // firmware that silently moved a wake dependency onto another device.
    template<class Matches>
    static bool inventory(unsigned count, Matches matches) {
        if (count != 46) return false;
        char cpu[] = "\\_SB.PR0" "0000000000000000";
        char shortCpu[] = "\\_SB.PR10";
        for (unsigned i = 0; i < 22; ++i) {
            cpu[sizeof(cpu) - 2] = shortCpu[sizeof(shortCpu) - 2] = '0' + i % 10;
            shortCpu[sizeof(shortCpu) - 3] = '0' + i / 10;
            if (!matches(i < 10 ? cpu : shortCpu, "D0")) return false;
        }
        char port[] = "\\_SB.PC00.RP00";
        for (unsigned i = 1; i <= 11; ++i) {
            port[sizeof(port) - 2] = '0' + i % 10;
            port[sizeof(port) - 3] = '0' + i / 10;
            if (!matches(port, "D0/0x81")) return false;
        }
        if (!matches("\\_SB.PC00.HDAS", "D0/0x81") || !matches("\\_SB.PC00.HECI", "D0/0x81"))
            return false;
        static const char *const d3[] = {
            "\\_SB.PC00.GFX0", "\\_SB.PC00.GNA0", "\\_SB.PC00.I2C0", "\\_SB.PC00.I2C1",
            "\\_SB.PC00.I2C4", "\\_SB.PC00.RP12", "\\_SB.PC00.TDM0", "\\_SB.PC00.TRP0",
            "\\_SB.PC00.TRP1", "\\_SB.PC00.TXHC", "\\_SB.PC00.XHCI"
        };
        for (const char *path : d3) if (!matches(path, "D3")) return false;
        return true;
    }

    enum class Outcome { Unsupported, Busy, CleanupFailed, Unsafe, WakePending, FirmwareError, IdleError, Returned };
    struct Result {
        Outcome outcome;
        unsigned failedEntry = 0;
        unsigned failedExits = 0; // bit per _DSM function
        bool restoreFailed = false;
    };

    // The host must arm wake before draining work. Even a failed prepare
    // can leave partial device state, so it always gets a matching restore.
    // idleIfClear owns the final atomic wake check and the CPU wait.
    template<class Host>
    Result run(uint64_t intel, uint64_t microsoft, Host &host) {
        if (busy) return {Outcome::Busy};
        if (fault) return {Outcome::CleanupFailed};
        if (!recognized(intel, microsoft) || !host.inventoryMatches()) return {Outcome::Unsupported};
        busy = true;
        Result result{Outcome::Unsafe};
        unsigned depth = 0;
        if (host.prepare()) {
            for (;;) {
                if (host.pending()) { result.outcome = Outcome::WakePending; break; }
                if (!host.ready()) break;
                if (depth == sizeof(steps) / sizeof(steps[0])) {
                    result.outcome = host.idleIfClear();
                    break;
                }
                // A failed AML invocation may have already touched the EC.
                // Include it in rollback even if no result buffer came back.
                Pair op = steps[depth++];
                if (!host.notify(op.interface, op.enter)) {
                    result.outcome = Outcome::FirmwareError;
                    result.failedEntry = op.enter;
                    break;
                }
            }
        }
        while (depth) {
            Pair op = steps[--depth];
            if (!host.notify(op.interface, op.exit)) result.failedExits |= 1U << op.exit;
        }
        result.restoreFailed = !host.restore();
        fault = result.failedExits || result.restoreFailed;
        if (fault) result.outcome = Outcome::CleanupFailed;
        busy = false;
        return result;
    }

private:
    bool busy = false, fault = false;
};
}
