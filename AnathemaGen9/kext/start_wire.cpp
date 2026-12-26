// start_wire.h says what this is.
// SPDX-License-Identifier: MIT
#include "start_wire.h"
#include "start_store.h"

extern "C" void mk_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

namespace g9start {
namespace {

void leftAlone(const Machine &m)
{
	mk_log("the chip is left alone: %s", whyText(m.why));
	if (m.why == UNREADABLE) {
		// nothing is known of earlier starts, and another build would read it no better
		mk_log("to try again: restart, which reads it again; if that does not help, remove /private/var/db/anathema-gen9.state and restart");
		return;
	}
	const char *again = m.why == FAILED_LAST && m.note.failures < GIVE_UP ? "the next start tries again" :
	                    m.why == DOUBT ? "the next start tries again" :
	                    m.why == PROOFS_FAILED ? "start with anxgen9=1 or 2" : "another build starts fresh";
	mk_log("to try again: %s, or remove /private/var/db/anathema-gen9.state and restart", again);
}

void apply(Wire *w, const Host &h, uint32_t actions)
{
	if (actions & WRITE) {
		uint8_t b[sizeof(Note)];
		encode(w->machine.note, b);
		start_store_write(b);
	}
	if (actions & TOUCH) w->touch = 1;
	if (actions & OFFER) h.offer(h.ctx);
	if (actions & TAKE) h.takeAway(h.ctx, whyText(w->machine.why));
	// by name once more: the pid may be another program's by now
	if ((actions & RESTART) && h.isWindowServer(h.ctx, w->wsPid)) {
		mk_log("restarting the window server (%s)", whyText(w->machine.why));
		h.kill(h.ctx, w->wsPid);
	}
}

}

void wireBegin(Wire *w, const Host &h, const char *build, uint32_t mode)
{
	w->build = build;
	w->mode = mode;
	if (!start_store_init()) {
		mk_log("the chip is left alone: no thread for the start note");
		return;
	}
	start_store_load();
	w->stage = 1;
}

bool wireStep(Wire *w, const Host &h, int pid, uint64_t now, bool chipLost, bool noVk)
{
	Machine *m = &w->machine;
	if (w->stage == 1) {
		uint8_t b[sizeof(Note) + 1];
		size_t n = 0;
		const int got = start_store_loaded(b, sizeof(b), &n);
		if (got) {
			w->stage = 2;
			w->tickedAt = now;
			apply(w, h, boot(m, got > 0 ? READ_OK : READ_FAILED, b, n, w->build, w->mode != 3));
			if (m->phase == OFF) leftAlone(*m);
		}
	}
	if (w->stage != 2) return false;
	if (noVk) apply(w, h, noVulkan(m));		// first: what follows must see the chip taken
	if (m->phase == ARMING)
		if (const int done = start_store_done()) {
			apply(w, h, written(m, done > 0));
			if (done < 0) leftAlone(*m);
		}
	if (m->asked && now - w->lookedAt >= 500000000ull) {
		w->lookedAt = now;
		if (!h.isWindowServer(h.ctx, w->wsPid)) apply(w, h, died(m));
	}
	if (pid) {
		if (m->asked && pid != w->wsPid) apply(w, h, died(m));
		const bool anew = !m->asked || pid != w->wsPid;
		w->wsPid = pid;
		if (anew) h.watch(h.ctx);
		apply(w, h, asked(m));
	}
	if (chipLost) apply(w, h, lost(m));
	if (m->asked && !m->picture && h.watched(h.ctx)) apply(w, h, picture(m));
	const uint64_t ms = (now - w->tickedAt) / 1000000;
	if (ms) {
		w->tickedAt += ms * 1000000;
		apply(w, h, tick(m, ms > 0xFFFFFFFF ? 0xFFFFFFFF : (uint32_t)ms));
	}
	const bool touch = w->touch;
	w->touch = 0;
	return touch;
}

void wireProofs(Wire *w, const Host &h, bool ok, Use use, uint64_t now)
{
	w->tickedAt = now;		// the proofs' own time counts for nothing
	apply(w, h, ok ? passed(&w->machine, use) : proofsFailed(&w->machine));
}

void wireWake(Wire *w, uint64_t now)
{
	wake(&w->machine);
	w->tickedAt = now;		// the time asleep does not count
}

void wireShutdown(Wire *w, const Host &h)
{
	if (w->stage == 2) {
		apply(w, h, shutdown(&w->machine));
		start_store_wait(2000);		// before the volume goes
	}
	w->stage = 0;
}

}
