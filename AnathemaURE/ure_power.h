#pragma once

// Work-loop state only. The network family can disable before or after
// the power callback. Only an interface we stopped ourselves needs a kick.
struct UrePower {
    bool asleep, removed, restart, needsInit, drainFailed;
    unsigned downs, resumes, errors, restores, losses, tries;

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
        tries = 0;
        ++resumes;
        return true;
    }
    void disable() { restart = false; tries = 0; }
    void detach() { removed = true; disable(); }
    bool available() const { return !removed && !asleep; }

    bool drained(bool all) {
        drainFailed = !all;
        if (drainFailed) ++errors;
        return !drainFailed;
    }
    // The chip stopped answering with the interface up: as after sleep, without the sleep.
    void lost() {
        if (!available()) return;
        restart = needsInit = true;
        ++losses;
    }
    // A restart failed. The seconds until the next one; 0: no more.
    unsigned retry() {
        if (!available() || tries >= 8) return 0;
        restart = true;
        const unsigned wait = 1u << tries++;
        return wait > 30 ? 30 : wait;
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
        tries = 0;
    }
};
