// Owned by the device work loop. The first sample after a resume must
// refresh policy even when the device's physical state hasn't changed.
#pragma once

struct PollPower {
    enum Change { Unchanged, Pause, Restart };
    bool paused = false;
    bool refresh = false;
    unsigned resumes = 0;

    Change transition(bool powered) {
        if (powered == !paused) return Unchanged;
        paused = !powered;
        if (paused) return Pause;
        ++resumes;
        refresh = true;
        return Restart;
    }
    bool takeRefresh() {
        if (paused || !refresh) return false;
        refresh = false;
        return true;
    }
};
