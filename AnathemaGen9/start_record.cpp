// start_record.h says what this is.
// SPDX-License-Identifier: MIT
#include "start_record.h"

namespace g9start {
namespace {

void zero(void *p, size_t n) { for (size_t i = 0; i < n; i++) static_cast<uint8_t *>(p)[i] = 0; }
void copy(void *d, const void *s, size_t n)
{
	for (size_t i = 0; i < n; i++) static_cast<uint8_t *>(d)[i] = static_cast<const uint8_t *>(s)[i];
}

uint32_t crc32(const uint8_t *p, size_t n)
{
	uint32_t c = 0xFFFFFFFF;
	for (size_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
	}
	return ~c;
}

// counters that only need to reach a limit stop there
uint32_t upTo(uint32_t v, uint32_t add, uint32_t limit) { return add >= limit - (v < limit ? v : limit) ? limit : v + add; }

uint32_t arm(Machine *m)
{
	m->note.state = TRYING;
	m->phase = ARMING;
	m->why = WAITING;
	return WRITE;
}

uint32_t settle(Machine *m, Why why, uint32_t failures)
{
	m->note.state = SETTLED;
	m->note.failures = failures;
	m->phase = OFF;
	m->why = why;
	return WRITE;
}

uint32_t takeAway(Machine *m, Why why)
{
	uint32_t a = 0;
	if (m->offered) a |= TAKE;
	if (m->asked) a |= RESTART;
	// after a good start the disk says "settled": the next start must hear of this one
	if (m->note.state != TRYING) {
		m->note.state = TRYING;
		a |= WRITE;
	}
	m->phase = OFF;
	m->why = why;
	m->asked = m->picture = 0;
	return a;
}

}

void encode(const Note &n, uint8_t out[sizeof(Note)])
{
	copy(out, &n, sizeof(Note));
	const uint32_t c = crc32(out, offsetof(Note, crc));
	copy(out + offsetof(Note, crc), &c, sizeof(c));
}

bool decode(const void *p, size_t n, Note *out)
{
	if (n != sizeof(Note)) return false;
	Note v;
	copy(&v, p, sizeof(v));
	if (v.magic != MAGIC || v.version != VERSION || v.crc != crc32(static_cast<const uint8_t *>(p), offsetof(Note, crc)))
		return false;
	if (v.state != SETTLED && v.state != TRYING && v.state != REFUSED) return false;
	*out = v;
	return true;
}

const char *whyText(Why w)
{
	switch (w) {
	case ALLOWED: return "allowed";
	case UNREADABLE: return "the start note can't be read";
	case DOUBT: return "the start note is damaged or of another format";
	case FAILED_LAST: return "the last start with the chip did not end well";
	case GIVEN_UP: return "this build failed twice in a row";
	case PROOFS_FAILED: return "the proofs of this build failed on this PC";
	case UNWRITABLE: return "the start note can't be written";
	case NO_PICTURE: return "the window server drew nothing";
	case CHIP_LOST: return "the chip is lost";
	case CRASHING: return "the window server keeps dying";
	case SHUTDOWN: return "shutting down";
	case WAITING: return "waiting for the start note";
	case NO_USE: return "nothing more is asked of the chip";
	case NO_VULKAN: return "no usable Vulkan device for the desktop";
	}
	return "?";
}

uint32_t boot(Machine *m, Read r, const void *bytes, size_t n, const char *build, bool retryProofs)
{
	zero(m, sizeof(*m));
	m->note.magic = MAGIC;
	m->note.version = VERSION;
	for (size_t i = 0; i < BUILD && build[i]; i++) m->note.build[i] = build[i];
	m->note.boots = 1;
	if (r != READ_OK) {
		m->phase = OFF;
		m->why = UNREADABLE;
		return 0;
	}
	if (!n) return arm(m);
	Note old;
	// whatever it was: this start takes the processor, and a readable note again lets the next one try
	if (!decode(bytes, n, &old)) return settle(m, DOUBT, 1);
	m->note.boots = old.boots + 1;
	bool same = true;
	for (size_t i = 0; i < BUILD; i++) same = same && old.build[i] == m->note.build[i];
	if (!same) return arm(m);		// another build has its own tries, whatever this note says
	m->note.flags = old.flags;
	if (old.state == TRYING) return settle(m, FAILED_LAST, upTo(old.failures, 1, GIVE_UP));
	const bool refused = old.state == REFUSED;
	if ((refused && !retryProofs) || (!refused && old.failures >= GIVE_UP)) {
		m->phase = OFF;
		m->why = refused ? PROOFS_FAILED : GIVEN_UP;
		return 0;
	}
	m->note.failures = old.failures;
	return arm(m);
}

uint32_t written(Machine *m, bool ok)
{
	if (m->phase != ARMING) return 0;
	if (!ok) {
		m->phase = OFF;
		m->why = UNWRITABLE;
		return 0;
	}
	m->phase = TOUCHING;
	m->why = ALLOWED;
	return TOUCH;
}

uint32_t proofsFailed(Machine *m)
{
	if (m->phase != TOUCHING) return 0;
	const uint32_t a = settle(m, PROOFS_FAILED, 0);
	m->note.state = REFUSED;
	return a;
}

uint32_t passed(Machine *m, Use use)
{
	if (m->phase != TOUCHING) return 0;
	if (use == USE_NONE) return settle(m, NO_USE, 0);
	m->phase = OFFERED;
	if (use != USE_DESKTOP) return 0;
	m->desktop = m->offered = 1;
	return OFFER;
}

uint32_t asked(Machine *m)
{
	if (!mayOpen(m)) {
		// it opened the display pipes before the chip was taken away and only now asks: it would stay black
		if (m->offered && m->why != SHUTDOWN && !m->lateRestart) {
			m->lateRestart = 1;
			return RESTART;
		}
		return 0;
	}
	if (!m->asked) {
		m->asked = m->everAsked = 1;
		m->picture = 0;
		m->waitMs = 0;
	}
	return 0;
}

uint32_t picture(Machine *m)
{
	if (!mayOpen(m) || !m->asked || m->picture) return 0;
	m->picture = m->hadPicture = 1;
	m->stayMs = 0;
	return 0;
}

uint32_t died(Machine *m)
{
	if (!mayOpen(m) || !m->asked) return 0;
	m->asked = m->picture = 0;
	if (!m->deaths || m->deathMs >= DEATH_WINDOW_MS) {
		m->deaths = 1;
		m->deathMs = 0;
	} else {
		m->deaths++;
	}
	// the dead one needs no restart; should the next have its display pipes open already, asked() restarts it
	if (m->deaths >= DEATHS) return takeAway(m, CRASHING);
	return 0;
}

uint32_t lost(Machine *m)
{
	if (!running(m)) return 0;
	return takeAway(m, CHIP_LOST);
}

uint32_t noVulkan(Machine *m)
{
	if (!mayOpen(m)) return 0;
	// the one that told exits by itself: nothing is to be restarted, neither now nor when it opens something once more
	m->lateRestart = 1;
	return takeAway(m, NO_VULKAN) & ~(uint32_t)RESTART;
}

uint32_t tick(Machine *m, uint32_t ms)
{
	if (m->asleep || !running(m)) return 0;
	if (m->deaths) m->deathMs = upTo(m->deathMs, ms, DEATH_WINDOW_MS);
	if (m->desktop) {		// what counts for the desktop is its picture
		if (!m->asked) return 0;
		if (!m->picture) {
			m->waitMs = upTo(m->waitMs, ms, NO_PICTURE_MS);
			return m->waitMs >= NO_PICTURE_MS ? takeAway(m, NO_PICTURE) : 0;
		}
	}
	if (m->phase != OFFERED) return 0;
	m->stayMs = upTo(m->stayMs, ms, STAY_MS);
	if (m->stayMs < STAY_MS) return 0;
	m->phase = GOOD;
	m->note.state = SETTLED;
	m->note.failures = 0;
	return WRITE;
}

uint32_t shutdown(Machine *m)
{
	if (m->phase == OFF) return 0;
	// ARMING: nothing was touched. TOUCHING: the proofs did not end, so the note stays
	const bool undecided = m->phase == ARMING || m->phase == OFFERED;
	const bool nothingAgainst = !m->everAsked || m->hadPicture;
	m->phase = OFF;
	m->why = SHUTDOWN;
	// asked and never drew: that stays "trying", a black screen is a reason to shut down
	if (!undecided || !nothingAgainst) return 0;
	m->note.state = SETTLED;
	return WRITE;
}

void sleep(Machine *m) { m->asleep = 1; }
void wake(Machine *m) { m->asleep = 0; }

}
