#pragma once

// Work-loop state only. The network family can disable before or after
// the power callback. Only an interface we stopped ourselves needs a kick.
struct UrePower {
    bool asleep, removed, restart, needsInit, drainFailed;
    unsigned downs, resumes, errors, restores;

    bool down(bool running) {
        if (removed || asleep) return false;
        asleep = needsInit = true;
        restart |= running;
        ++downs;
        return true;
    }
    bool up() {
        if (removed || !asleep) return false;
        asleep = false;
        ++resumes;
        return true;
    }
    void disable() { restart = false; }
    void detach() { removed = true; disable(); }
    bool available() const { return !removed && !asleep; }

    bool drained(bool in, bool out, unsigned armed, unsigned freeTx, unsigned total) {
        drainFailed = !in || !out || armed || freeTx != total;
        if (drainFailed) ++errors;
        return !drainFailed;
    }
    bool takeRestart() {
        if (!available() || !restart) return false;
        restart = false;
        return true;
    }
    void initialized(bool success) {
        if (!success) { ++errors; return; }
        if (needsInit) ++restores;
        restart = needsInit = false;
    }
};
