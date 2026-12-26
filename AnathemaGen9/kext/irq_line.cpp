// irq_line.h says what this is.
// SPDX-License-Identifier: MIT
#include "irq_line.h"

namespace g9irq {

const char *whyText(Why w)
{
	switch (w) {
	case ARMED: return "in use";
	case NO_MSI: return "the device offers no MSI";
	case NO_SOURCE: return "no event source for the MSI";
	case MASTER_MUTE: return "the master interrupt control reads all ones";
	case ENABLED_ELSEWHERE: return "another interrupt is enabled, which is not ours to deliver";
	case STORM: return "too many interrupts that were not the render engine's";
	case WHYS: break;
	}
	return "?";
}

void say(Line *l, Why why, uint32_t reg, uint32_t value)
{
	if (l->said & (1u << why)) return;
	l->said |= 1u << why;
	l->h.say(l->h.ctx, why, reg, value);
}

Why arm(Line *l)
{
	if (l->on) return ARMED;
	if (storm(l)) return STORM;
	const uint32_t master = l->h.rd(l->h.ctx, MASTER);
	if (master == 0xFFFFFFFF) {
		say(l, MASTER_MUTE);
		return MASTER_MUTE;
	}
	// read just before: whoever set one of these expects nobody to deliver it
	for (const Enable &e : OTHERS) {
		const uint32_t v = l->h.rd(l->h.ctx, e.reg);
		if (v & e.mask) {
			say(l, ENABLED_ELSEWHERE, e.reg, v);
			return ENABLED_ELSEWHERE;
		}
	}
	l->found = master & MASTER_ON;		// the only bit that takes a write
	l->strangers = 0;
	l->on = true;
	__atomic_store_n(&l->armed, 1, __ATOMIC_SEQ_CST);	// before the first interrupt can come
	l->h.wr(l->h.ctx, MASTER, MASTER_ON);
	return ARMED;
}

void disarm(Line *l)
{
	if (!l->on) return;
	l->on = false;
	// Sequentially consistent on both sides: a handler either sees this, or is seen here inside
	__atomic_store_n(&l->armed, 0, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&l->inside, __ATOMIC_SEQ_CST)) l->h.pause(l->h.ctx);
	l->h.wr(l->h.ctx, MASTER, l->found);	// only now: a handler on its way out sets the master
}

void handle(Line *l)
{
	__atomic_fetch_add(&l->inside, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&l->armed, __ATOMIC_SEQ_CST)) {
		// off and on again: whatever is still pending then makes a new message
		l->h.wr(l->h.ctx, MASTER, 0);
		const bool ours = l->h.ours(l->h.ctx);
		l->strangers = ours ? 0 : l->strangers + 1;
		const bool over = l->strangers >= STRANGERS;
		if (over) {
			__atomic_store_n(&l->armed, 0, __ATOMIC_SEQ_CST);
			__atomic_store_n(&l->storm, 1, __ATOMIC_RELEASE);
		}
		l->h.wr(l->h.ctx, MASTER, over ? l->found : MASTER_ON);
		if (ours || over) l->h.wake(l->h.ctx);		// over: for the worker to see it
	}
	__atomic_fetch_sub(&l->inside, 1, __ATOMIC_SEQ_CST);
}

void lineOn(void *p)
{
	Line *l = static_cast<Line *>(p);
	if (l->gone) return;
	l->h.enable(l->h.ctx);			// the handler first: a message that finds none is lost
	if (arm(l) != ARMED) l->h.disable(l->h.ctx);
}

void lineOff(void *p)
{
	Line *l = static_cast<Line *>(p);
	if (l->gone) return;
	disarm(l);
	l->h.disable(l->h.ctx);
}

void lineGone(void *p)
{
	Line *l = static_cast<Line *>(p);
	if (l->gone) return;
	lineOff(l);
	l->gone = true;
	l->h.remove(l->h.ctx);
}

}
