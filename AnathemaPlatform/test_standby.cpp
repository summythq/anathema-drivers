#include "standby.h"
#include <cassert>
#include <cstdio>
#include <vector>
#include <map>
#include <string>
#include <fstream>

using LowPower::Standby;
using Outcome = Standby::Outcome;

struct Host {
    Standby transaction;
    std::vector<unsigned> calls;
    unsigned errors = 0, cancelAt = 0, unsafeAt = 0, checks = 0;
    bool inventoryMatches() { return valid; }
    bool valid = true, prepared = true, restored = true, nested = false;
    Outcome idle = Outcome::Returned;
    Standby::Result run() { return transaction.run(127, 385, *this); }
    bool prepare() {
        calls.push_back(10);
        if (nested) assert(run().outcome == Outcome::Busy);
        return prepared;
    }
    bool pending() { return ++checks == cancelAt; }
    bool ready() { return checks != unsafeAt; }
    Outcome idleIfClear() { calls.push_back(11); return idle; }
    bool notify(Standby::Interface interface, unsigned fn) {
        assert(interface == (fn == 7 || fn == 8 ? Standby::Microsoft : Standby::Intel));
        calls.push_back(fn);
        return !(errors & (1U << fn));
    }
    bool restore() { calls.push_back(12); return restored; }
};

int main(int argc, char **argv) {
    std::map<std::string, std::string> constraints;
    if (argc == 2) {
        std::ifstream input(argv[1]);
        std::string path, state;
        while (input >> path >> state) assert(constraints.emplace(path, state).second);
    } else {
        // Exercise the exact expanded firmware labels in normal CI too.
        char path[40];
        for (unsigned i = 0; i < 22; ++i) {
            snprintf(path, sizeof(path), i < 10 ? "\\_SB.PR%017u" : "\\_SB.PR%u", i);
            constraints[path] = "D0";
        }
        for (unsigned i = 1; i <= 11; ++i) {
            snprintf(path, sizeof(path), "\\_SB.PC00.RP%02u", i);
            constraints[path] = "D0/0x81";
        }
        for (auto name : {"HDAS", "HECI"}) constraints[std::string("\\_SB.PC00.") + name] = "D0/0x81";
        for (auto name : {"I2C0", "I2C1", "I2C4", "GNA0", "GFX0", "TRP0", "TRP1", "TDM0", "RP12", "XHCI", "TXHC"})
            constraints[std::string("\\_SB.PC00.") + name] = "D3";
    }
    auto matches = [&](const char *name, const char *target) {
        return constraints.count(name) && constraints.at(name) == target;
    };
    assert(Standby::inventory(constraints.size(), matches));
    assert(!Standby::inventory(45, matches) && !Standby::inventory(47, matches));
    for (auto &row : constraints) {
        auto saved = row.second;
        row.second = "changed";
        assert(!Standby::inventory(constraints.size(), matches));
        row.second = saved;
    }
    puts("all 46 P1 constraints matched and individual changes rejected");
    Host changed;
    changed.valid = false;
    assert(changed.run().outcome == Outcome::Unsupported && changed.calls.empty());
    Host unsupported;
    for (unsigned i = 0; i < 10; ++i) {
        assert(unsupported.transaction.run(127 ^ (1U << i), 385, unsupported).outcome == Outcome::Unsupported);
        assert(unsupported.transaction.run(127, 385 ^ (1U << i), unsupported).outcome == Outcome::Unsupported);
    }
    assert(unsupported.calls.empty());
    Host partial;
    partial.prepared = false;
    assert(partial.run().outcome == Outcome::Unsafe);
    assert(partial.calls == std::vector<unsigned>({10, 12}));

    const std::vector<unsigned> cancel[] = {
        {10, 12}, {10, 3, 4, 12}, {10, 3, 7, 8, 4, 12}, {10, 3, 7, 5, 6, 8, 4, 12}
    };
    for (unsigned i = 0; i < 4; ++i) {
        Host wake, device;
        wake.cancelAt = device.unsafeAt = i + 1;
        assert(wake.run().outcome == Outcome::WakePending && wake.calls == cancel[i]);
        assert(device.run().outcome == Outcome::Unsafe && device.calls == cancel[i]);
        if (!i) continue;
        Host fail;
        unsigned entry = cancel[i][i];
        fail.errors = 1U << entry;
        auto result = fail.run();
        assert(result.outcome == Outcome::FirmwareError && result.failedEntry == entry);
        assert(!result.failedExits && fail.calls == cancel[i]);
    }
    for (Outcome idle : {Outcome::Returned, Outcome::IdleError, Outcome::WakePending}) {
        Host normal;
        normal.nested = true;
        normal.idle = idle;
        assert(normal.run().outcome == idle);
        assert(normal.calls == std::vector<unsigned>({10, 3, 7, 5, 11, 6, 8, 4, 12}));
    }
    for (unsigned mask = 0; mask < 16; ++mask) {
        Host fail;
        fail.errors = (mask & 1 ? 1U << 6 : 0) | (mask & 2 ? 1U << 8 : 0) | (mask & 4 ? 1U << 4 : 0);
        fail.restored = !(mask & 8);
        auto result = fail.run();
        assert(result.outcome == (mask ? Outcome::CleanupFailed : Outcome::Returned));
        assert(result.failedExits == fail.errors && result.restoreFailed == !fail.restored);
        assert(fail.calls == std::vector<unsigned>({10, 3, 7, 5, 11, 6, 8, 4, 12}));
        fail.calls.clear();
        assert(fail.run().outcome == (mask ? Outcome::CleanupFailed : Outcome::Returned));
        if (mask) assert(fail.calls.empty());
    }
    puts("P1 standby notification ordering, cancellation and rollback: ok");
}
