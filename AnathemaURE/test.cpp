#include "ure_hw.h"
#include "ure_power.h"
#include <cassert>
#include <cstdio>

int main() {
    assert(ureRevision(0x5c00) == URE_CHIP_VER_5C00);
    assert(ureRevision(0x5c10) == URE_CHIP_VER_5C10);
    assert(ureRevision(0x5c20) == URE_CHIP_VER_5C20);
    assert(ureRevision(0x5c3f) == URE_CHIP_VER_5C30);
    assert(!ureRevision(0) && !ureRevision(0xffff) && !ureRevision(0x6000));
    UrePower pm{};
    assert(pm.available() && !pm.up() && !pm.takeRestart());
    assert(pm.down(true) && !pm.available() && !pm.down(false));
    assert(!pm.takeRestart() && pm.drained(true));
    assert(pm.up() && !pm.up() && pm.takeRestart() && !pm.takeRestart());
    pm.initialized(false);
    assert(pm.needsInit && !pm.restores && pm.errors == 1);
    pm.initialized(true);
    assert(!pm.needsInit && pm.restores == 1 && pm.downs == 1 && pm.resumes == 1);

    // Family disable on either side of power down cancels automatic restart.
    pm.disable();
    assert(pm.down(false) && pm.up() && !pm.takeRestart() && pm.needsInit);
    assert(pm.down(true));
    pm.disable();
    assert(pm.up() && !pm.takeRestart());
    assert(pm.down(true) && pm.up());
    pm.initialized(true); // Family enable won the race with the queued kick.
    assert(!pm.takeRestart());
    assert(pm.down(true) && pm.up() && pm.down(false) && pm.up());
    assert(pm.takeRestart()); // Second sleep before the kick ran.

    assert(!pm.drained(false) && pm.drainFailed && pm.errors == 2);
    assert(pm.drained(true) && !pm.drainFailed);

    // An adapter that does not come back is tried for two minutes, then left.
    unsigned seconds = 0, tries = 0;
    while (unsigned wait = pm.retry()) {
        assert(pm.takeRestart());
        seconds += wait;
        assert(++tries < 20);
    }
    assert(tries == 8 && seconds == 121 && !pm.restart);
    pm.disable();       // the interface down and up, or sleep, starts the count anew
    assert(pm.retry() == 1 && pm.retry() == 2);
    assert(pm.down(false) && !pm.retry() && pm.up() && pm.takeRestart() && pm.retry() == 1);
    pm.initialized(true);
    pm.lost();
    assert(pm.losses == 1 && pm.needsInit && pm.takeRestart());
    assert(pm.down(true));
    pm.detach();
    pm.lost();
    assert(!pm.available() && !pm.up() && !pm.takeRestart() && !pm.retry() && pm.losses == 1);
    puts("ure power ordering, retries and transfer drain: ok");
}
