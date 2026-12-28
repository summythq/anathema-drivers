// accel_g9: the shared GPU user client's backend (accel.h) on the Gen9 core (g9.h).
//
// Locking (SPEC D4). One lock, `lock`, around every call of the core and everything in this file. It is below all of the client's
// locks (the client holds a connection's lock in vm_init, map, unmap and chan_alloc/free, a channel's in room and push, pollLock in
// completed and error), and nothing here calls back into the client with it held (notify runs after it). No wait keeps it: every wait
// is a sleep on it. completed and error read two words and take no lock at all, so the client's poller never waits for a pump that is
// busy with a reset.
//
// One connection is one G9Client (made at vm_init: a connection that only uses sync objects takes no slot and no memory). Its channels
// share it, so they share the hardware context: every batch sets the state it needs. Jobs run in the order pushed.
//
// Sequence numbers. push returns a number of the channel (1, 2, ...). A push of more than G9_JOB_BATCHES batches becomes several jobs,
// all queued in one hold of the lock or none. `marks` says which job ends which number; completed is the number of the last mark whose
// job the chip FINISHED (never merely ended). An empty push takes the number of the job before it.
//
// After a hang. The guilty connection's channels report error and completed stays at the last job that did finish. The client then marks
// their fences lost, which wakes every waiter; the next EXEC fails. The same when the chip is lost, when the core goes away, and when
// we give a connection up (below). Other connections notice nothing.
//
// Unmap returns AGPU_OK only when the chip can't reach the pages. Meanwhile pushes of the connection wait. It waits for the jobs sent
// before it; after kUnmapNs, or kKilledNs after the thread was told to abort, the connection is given up (g9Leave), which ends its work
// within the core's 200 ms. With a lost chip the answer is AGPU_ENODEV and the pages must not be reused: see nvc_accel_bo_keep.
//
// Close never waits long: g9Leave, then a bounded wait, then the worker thread finishes it. A killed program: waits of ours end at its
// abort (push, room) or within kKilledNs (unmap). Sleep: queued work stays; unmap waits until after the wake, the time asleep not
// counted against its limit.
//
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <sys/systm.h>
#include <libkern/libkern.h>
#include "accel_g9.h"

extern "C" uint64_t mk_now_ns(void);
extern "C" void mk_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

namespace {

constexpr uint64_t PAGE = 4096, SPACE = 1ull << 48, HAW = 1ull << 39;		// HAW: what g9Map takes
constexpr uint32_t MARKS = 1056;		// jobs of a connection that have not finished: its queue (1024) and a turn (16), with room
constexpr uint32_t ROOM = 512 + 2;		// what the client asks room for at most: 512 pushes and its "+2"
constexpr uint32_t STEP_US = 200;
// the pump's sleep while work is out and completion interrupts arrive (SPEC D19): they wake it, this only covers a lost one
constexpr uint32_t LONG_STEP_US = 2000;

struct Mark { uint64_t job, value; };

}

struct nvc_accel_chan {
	nvc_accel_conn *conn;
	nvc_accel_chan *next;
	uint64_t seq;				// last number given out
	uint64_t completed;			// atomic
	uint32_t error;				// atomic
	uint32_t head, count;
	Mark marks[MARKS];
};

struct nvc_accel_conn {
	nvc_accel_conn *next;
	G9Client *client;			// nullptr before vm_init, and once the core is gone
	nvc_accel_chan *chans;
	uint32_t holding;			// unmaps under way: no job is sent meanwhile
	bool left;					// given up: g9Leave
};

struct nvc_accel_bo {
	uint64_t pages, *bus;
	uint32_t flags;
	bool reached;				// mapped at some time: the chip may have its pages in mind
};

namespace {

struct State {
	IOLock *lock;
	G9 *core;
	AccelG9Info info;
	nvc_accel_conn *conns;
	G9Client *orphans[G9_CLIENTS];		// closed, but the core is not done with them yet
	uint32_t norphans;
	bool asleep, kicked, lostTold;
	bool unsafe;				// a core that went away while lost: what it mapped is never safe
	int event, pumpEvent;
	uint64_t unmapNs, pushNs, killedNs;
	void (*notify)(void);
	// the completion interrupt
	AccelG9Line line;		// all nullptr: polling alone
	bool battery;
	uint32_t stepUs;		// the pump's sleep while work is out
	uint64_t interrupts;		// of the core's, at the last pump
	uint32_t irqWoke;		// atomic: set by the handler, which takes no lock
} g;

bool lost() { return g.unsafe || (g.core && g9Lost(g.core)); }

// lock held: the connection has lost its device: the core is gone or lost, or it was given up, or it hung the engine
bool gone(const nvc_accel_conn *n) {
	return !g.core || lost() || n->left || (n->client && g9Dead(n->client));
}

void wake() { IOLockWakeup(g.lock, &g.event, false); }

// lock held, released while asleep. false: the thread is to abort (the program is being killed, or a signal came)
bool nap(uint32_t us, bool abortable) {
	uint64_t until;
	clock_interval_to_deadline(us, kMicrosecondScale, &until);
	return IOLockSleepDeadline(g.lock, &g.event, until, abortable ? THREAD_ABORTSAFE : THREAD_UNINT) != THREAD_INTERRUPTED;
}

// lock held: the jobs the chip finished become the channels' numbers. true: something the client watches changed
bool refresh(nvc_accel_conn *n) {
	const bool bad = gone(n);
	const uint64_t done = g.core && n->client ? g9Finished(n->client) : 0;
	bool changed = false;
	for (nvc_accel_chan *h = n->chans; h; h = h->next) {
		uint64_t v = h->completed;
		while (h->count && h->marks[h->head].job <= done) {
			v = h->marks[h->head].value;
			h->head = (h->head + 1) % MARKS;
			h->count--;
		}
		if (v != h->completed) {
			__atomic_store_n(&h->completed, v, __ATOMIC_RELEASE);
			changed = true;
		}
		if (bad && !h->error) {		// after completed: a reader that sees the error sees all that did finish
			__atomic_store_n(&h->error, 1, __ATOMIC_RELEASE);
			changed = true;
		}
	}
	return changed;
}

bool refreshAll() {
	bool changed = false;
	for (nvc_accel_conn *n = g.conns; n; n = n->next) changed |= refresh(n);
	if (g.core && g9Lost(g.core) && !g.lostTold) {
		g.lostTold = true;
		if (g.line.off) g.line.off(g.line.ctx);
		mk_log("gen9: the chip is lost: no more work for anyone");
		changed = true;
	}
	return changed;
}

void tell(bool changed) {
	void (*fn)(void) = __atomic_load_n(&g.notify, __ATOMIC_ACQUIRE);
	if (changed && fn) fn();
}

void kickLocked() {
	g.kicked = true;
	IOLockWakeup(g.lock, &g.pumpEvent, false);
}

// lock held: what the chip has finished by now is told, before a channel's unfinished work is judged
void pumpLocked() {
	if (g.core) g9Pump(g.core);
	refreshAll();
}

void giveUp(nvc_accel_conn *n) {
	if (n->left) return;
	n->left = true;
	if (g.core && n->client) g9Leave(g.core, n->client);
	kickLocked();
}

// lock held. Takes the channel out; work of it that is still out ends the whole connection, as the core can't take single jobs back
void dropChan(nvc_accel_conn *n, nvc_accel_chan *ch) {
	for (nvc_accel_chan **pp = &n->chans; *pp; pp = &(*pp)->next)
		if (*pp == ch) {
			*pp = ch->next;
			break;
		}
	if (ch->count && g.core && !lost()) giveUp(n);
	IOFree(ch, sizeof(*ch));
}

int fromG9(int r) {
	switch (r) {
	case G9_OK: return AGPU_OK;
	case G9_EINVAL: return AGPU_EINVAL;
	case G9_ENOMEM: return AGPU_ENOMEM;
	case G9_EAGAIN: return AGPU_EBUSY;
	default: return AGPU_ENODEV;
	}
}

const char *familyName(int f) {
	switch (f) {
	case G9_SKL: return "SKL";
	case G9_KBL: return "KBL";
	case G9_CFL: return "CFL";
	default: return "CML";
	}
}

}

// ---- the service's side

bool accel_g9_init(void) {
	if (g.lock) return true;
	g.lock = IOLockAlloc();
	g.stepUs = STEP_US;
	g.unmapNs = 10000000000ull;
	g.pushNs = 30000000000ull;		// above unmapNs: a push waits for an unmap of another thread
	g.killedNs = 2000000000ull;
	return g.lock != nullptr;
}

void accel_g9_limits(uint64_t unmap, uint64_t push, uint64_t killed) {
	IOLockLock(g.lock);
	if (unmap) g.unmapNs = unmap;
	if (push) g.pushNs = push;
	if (killed) g.killedNs = killed;
	IOLockUnlock(g.lock);
}

void accel_g9_attach(G9 *core, const AccelG9Info *info) {
	IOLockLock(g.lock);
	g.core = core;
	g.info = *info;
	g.asleep = g.lostTold = g.unsafe = false;
	g.norphans = 0;
	g.line = AccelG9Line{};
	g.stepUs = STEP_US;
	g.interrupts = 0;
	g9SetBattery(core, g.battery);
	IOLockUnlock(g.lock);
}

void accel_g9_battery(bool battery) {
	IOLockLock(g.lock);
	if (battery != g.battery) {
		g.battery = battery;
		if (g.core) g9SetBattery(g.core, battery);
	}
	IOLockUnlock(g.lock);
}

void accel_g9_line(const AccelG9Line *line) {
	IOLockLock(g.lock);
	g.line = *line;
	if (g.core && !g.asleep && !lost() && g.line.on) g.line.on(g.line.ctx);
	IOLockUnlock(g.lock);
}

void accel_g9_line_off(void) {
	IOLockLock(g.lock);
	if (g.line.off) g.line.off(g.line.ctx);
	IOLockUnlock(g.lock);
}

void accel_g9_irq_wake(void) {
	__atomic_store_n(&g.irqWoke, 1, __ATOMIC_RELEASE);
	// without the lock, which this context can't take. A wake between the pump's last look and its sleep is lost: then the step ends it
	IOLockWakeup(g.lock, &g.pumpEvent, false);
}

uint32_t accel_g9_step(void) {
	IOLockLock(g.lock);
	const uint32_t us = g.stepUs;
	IOLockUnlock(g.lock);
	return us;
}

int accel_g9_detach(void) {
	int r = G9_OK;
	IOLockLock(g.lock);
	if (g.core) {
		// first of all: g9Stop frees what a handler reads
		if (g.line.gone) g.line.gone(g.line.ctx);
		g.line = AccelG9Line{};
		g9Pump(g.core);
		refreshAll();				// what finished in time is told as finished
		for (nvc_accel_conn *n = g.conns; n; n = n->next) n->left = true;
		refreshAll();
		r = g9Stop(g.core);			// ends what runs and frees every client of the core
		g.core = nullptr;
		g.unsafe = r != G9_OK;
		for (nvc_accel_conn *n = g.conns; n; n = n->next) n->client = nullptr;
		g.norphans = 0;
	}
	wake();
	IOLockUnlock(g.lock);
	tell(true);
	return r;
}

bool accel_g9_pump(void) {
	bool busy = false, changed = false;
	IOLockLock(g.lock);
	if (g.core) {
		g9Pump(g.core);
		for (uint32_t i = 0; i < g.norphans;)
			if (g9TryClose(g.core, g.orphans[i]) == G9_EAGAIN) i++;
			else g.orphans[i] = g.orphans[--g.norphans];
		changed = refreshAll();
		busy = !g.asleep && !g9Lost(g.core) && (!g9Idle(g.core) || g.norphans);
		// long only while interrupts have arrived since the last pump
		G9Stats stats;
		g9GetStats(g.core, &stats);
		g.stepUs = busy && stats.interrupts != g.interrupts ? LONG_STEP_US : STEP_US;
		g.interrupts = stats.interrupts;
		wake();
	}
	IOLockUnlock(g.lock);
	tell(changed);
	return busy;
}

void accel_g9_idle(bool busy) {
	uint64_t until;
	IOLockLock(g.lock);
	if (!g.kicked && !__atomic_load_n(&g.irqWoke, __ATOMIC_ACQUIRE)) {
		clock_interval_to_deadline(busy ? g.stepUs : 100000, kMicrosecondScale, &until);
		IOLockSleepDeadline(g.lock, &g.pumpEvent, until, THREAD_UNINT);
	}
	__atomic_store_n(&g.irqWoke, 0, __ATOMIC_RELEASE);		// the pump follows
	g.kicked = false;
	IOLockUnlock(g.lock);
}

void accel_g9_kick(void) {
	IOLockLock(g.lock);
	kickLocked();
	IOLockUnlock(g.lock);
}

bool accel_g9_sleep(void) {
	bool ok = true;
	IOLockLock(g.lock);
	g.asleep = true;
	if (g.line.off) g.line.off(g.line.ctx);		// the master as found before the power goes
	if (g.core) ok = g9Sleep(g.core);
	const bool changed = refreshAll();
	IOLockUnlock(g.lock);
	tell(changed);
	return ok;
}

bool accel_g9_wake(void) {
	bool ok = true;
	IOLockLock(g.lock);
	if (g.core) ok = g9Wake(g.core);
	g.asleep = false;
	if (g.core && ok && g.line.on) g.line.on(g.line.ctx);		// decided anew
	const bool changed = refreshAll();
	wake();
	kickLocked();
	IOLockUnlock(g.lock);
	tell(changed);
	return ok;
}

extern "C" {

// ---- the device

int nvc_accel_ready(void) {
	if (!g.lock) return 0;
	IOLockLock(g.lock);
	const int r = g.core && !lost();
	IOLockUnlock(g.lock);
	return r;
}

int nvc_accel_mock(void) { return 0; }

// MAP_FIXED, VRAM and the rest of the bits: not offered
uint64_t nvc_accel_features(void) {
	return AGPU_FEATURE_EXEC | AGPU_FEATURE_ASYNC_BIND | AGPU_FEATURE_SYNC_TIMELINE | AGPU_FEATURE_SYNC_TRANSFER |
	       AGPU_FEATURE_WAIT_SUBMITTED | AGPU_FEATURE_SYNC_EXPORT;
}

uint64_t nvc_accel_vram(void) { return 0; }
uint64_t nvc_accel_vram_takes(uint64_t size) { return size; }

// The client limits "video memory" to shares of this and charges the page tables of every bound range to it, at an estimate that errs
// upwards. Ours are in system memory: a sixteenth of the machine's is the budget.
int nvc_accel_heap_size(nvc_accel_conn *c, uint64_t *bytes) {
	if (!c || !bytes) return AGPU_EINVAL;
	IOLockLock(g.lock);
	*bytes = g.info.memory / 16;
	const bool up = g.core != nullptr;
	IOLockUnlock(g.lock);
	return up ? AGPU_OK : AGPU_ENODEV;
}

int nvc_accel_device_info(nvc_accel_conn *c, struct agpu_device_info *out) {
	if (!c || !out) return AGPU_EINVAL;
	memset(out, 0, sizeof(*out));
	IOLockLock(g.lock);
	const AccelG9Info i = g.info;
	IOLockUnlock(g.lock);
	const G9Chip *chip = g9Probe(i.device);
	if (!chip) return AGPU_ENODEV;
	out->chipset = i.device;
	out->platform = AGPU_PLATFORM_IGP;
	out->vendor_id = i.vendor;
	out->device_id = i.device;
	out->subsystem_vendor_id = i.subvendor;
	out->subsystem_id = i.subdevice;
	out->pci_bus = i.bus;
	out->pci_dev = i.dev;
	out->pci_func = i.fn;
	out->revision = i.revision;
	snprintf(out->name, sizeof(out->name), "Intel %s (8086:%04x)", chip->name, i.device);
	snprintf(out->chip, sizeof(out->chip), "%s GT%u", familyName(chip->family), chip->gt);
	return AGPU_OK;
}

int nvc_accel_getparam(nvc_accel_conn *c, uint64_t param, uint64_t *value) {
	if (!c || !value) return AGPU_EINVAL;
	IOLockLock(g.lock);
	const AccelG9Info i = g.info;
	int rc = AGPU_OK;
	if (param == ANX_PARAM_DEVICE_LOST)
		*value = gone(c);
	else if (param >= ANX_PARAM_SLICE_MASK && param <= ANX_PARAM_TIMESTAMP) {
		if (!g.core) rc = AGPU_ENODEV;
		else {
			G9Info info;
			g9GetInfo(g.core, &info);		// reads registers: under the lock
			const uint64_t v[] = { info.sliceMask, info.subsliceMask, info.eus, info.timestampHz, info.timestamp };
			*value = v[param - ANX_PARAM_SLICE_MASK];
		}
	}
	IOLockUnlock(g.lock);
	if (param >= ANX_PARAM_SLICE_MASK && param <= ANX_PARAM_DEVICE_LOST) return rc;
	switch (param) {
	case AGPU_PARAM_DRIVER: *value = ANX_DRIVER_GEN9; break;
	case AGPU_PARAM_PCI_VENDOR: *value = i.vendor; break;
	case AGPU_PARAM_PCI_DEVICE:
	case AGPU_PARAM_CHIPSET_ID: *value = i.device; break;
	case AGPU_PARAM_BUS_TYPE: *value = 2; break;
	case AGPU_PARAM_FB_SIZE:
	case AGPU_PARAM_VRAM_BAR_SIZE:
	case AGPU_PARAM_VRAM_USED:
	case AGPU_PARAM_HAS_VMA_TILEMODE: *value = 0; break;
	case AGPU_PARAM_VA_KERNEL_START: *value = PAGE; break;
	case AGPU_PARAM_VA_BITS: *value = 48; break;
	case AGPU_PARAM_GPFIFO_ENTRIES: *value = ROOM; break;
	default: return AGPU_EINVAL;
	}
	return AGPU_OK;
}

int nvc_accel_class_list(nvc_accel_conn *, uint32_t, uint32_t *, uint32_t, uint32_t *n) {
	if (n) *n = 0;
	return AGPU_ENOSYS;
}

int nvc_accel_zcull_info(nvc_accel_conn *, struct agpu_zcull_info *) { return AGPU_ENOSYS; }

// ---- connections

int nvc_accel_open(nvc_accel_conn **out) {
	if (!out) return AGPU_EINVAL;
	*out = nullptr;
	if (!g.lock) return AGPU_ENODEV;
	nvc_accel_conn *n = static_cast<nvc_accel_conn *>(IOMallocZero(sizeof(nvc_accel_conn)));
	if (!n) return AGPU_ENOMEM;
	IOLockLock(g.lock);
	const bool up = g.core && !lost();
	if (up) {
		n->next = g.conns;
		g.conns = n;
	}
	IOLockUnlock(g.lock);
	if (!up) {
		IOFree(n, sizeof(*n));
		return AGPU_ENODEV;
	}
	*out = n;
	return AGPU_OK;
}

void nvc_accel_close(nvc_accel_conn *c) {
	if (!c) return;
	IOLockLock(g.lock);
	pumpLocked();
	while (c->chans) dropChan(c, c->chans);
	for (nvc_accel_conn **pp = &g.conns; *pp; pp = &(*pp)->next)
		if (*pp == c) {
			*pp = c->next;
			break;
		}
	if (G9Client *cl = g.core ? c->client : nullptr) {
		g9Leave(g.core, cl);
		kickLocked();
		const uint64_t start = mk_now_ns();
		while (g.core && g9TryClose(g.core, cl) == G9_EAGAIN) {
			// asleep, or something is very slow: the worker thread finishes it
			if ((g.asleep || mk_now_ns() - start > 3000000000ull) && g.norphans < G9_CLIENTS) {
				g.orphans[g.norphans++] = cl;
				break;
			}
			nap(STEP_US, false);
		}
	}
	const bool changed = refreshAll();
	IOLockUnlock(g.lock);
	tell(changed);
	IOFree(c, sizeof(*c));
}

// The kernel's part of the address space is for channel memory, of which there is none: the range is only checked
int nvc_accel_vm_init(nvc_accel_conn *c, uint64_t addr, uint64_t size) {
	if (!c || ((addr | size) & (PAGE - 1)) || addr < PAGE || addr >= SPACE || size > SPACE - addr) return AGPU_EINVAL;
	IOLockLock(g.lock);
	int rc = AGPU_OK;
	if (!g.core || lost() || c->left) rc = AGPU_ENODEV;
	else if (c->client) rc = AGPU_EINVAL;
	else {
		int err = G9_OK;
		c->client = g9Open(g.core, &err);
		if (!c->client) rc = fromG9(err);
	}
	IOLockUnlock(g.lock);
	return rc;
}

// ---- memory

// no video memory: "exhausted", which sends the client on to system memory where the program allows it
int nvc_accel_bo_vram(nvc_accel_conn *, uint64_t, uint64_t, uint32_t, nvc_accel_bo **out) {
	if (out) *out = nullptr;
	return AGPU_ENOSPC;
}

int nvc_accel_bo_pages(nvc_accel_conn *c, const uint64_t *phys, uint64_t npages, int cached, nvc_accel_bo **out) {
	if (out) *out = nullptr;
	if (!c || !phys || !out || !npages || npages > SPACE / PAGE) return AGPU_EINVAL;
	for (uint64_t i = 0; i < npages; i++)
		if ((phys[i] & (PAGE - 1)) || phys[i] >= HAW) return AGPU_EINVAL;
	nvc_accel_bo *bo = static_cast<nvc_accel_bo *>(IOMallocZero(sizeof(nvc_accel_bo)));
	if (!bo) return AGPU_ENOMEM;
	bo->bus = static_cast<uint64_t *>(IOMalloc(npages * sizeof(uint64_t)));
	if (!bo->bus) {
		IOFree(bo, sizeof(*bo));
		return AGPU_ENOMEM;
	}
	memcpy(bo->bus, phys, npages * sizeof(uint64_t));
	bo->pages = npages;
	bo->flags = cached ? 0 : G9_MAP_UNCACHED;
	*out = bo;
	return AGPU_OK;
}

int nvc_accel_bo_keep(nvc_accel_bo *bo) {
	if (!bo) return 0;
	IOLockLock(g.lock);
	const int r = bo->reached && lost();
	IOLockUnlock(g.lock);
	return r;
}

void nvc_accel_bo_free(nvc_accel_conn *, nvc_accel_bo *bo) {
	if (!bo) return;
	IOFree(bo->bus, bo->pages * sizeof(uint64_t));
	IOFree(bo, sizeof(*bo));
}

int nvc_accel_mapped(nvc_accel_conn *, uint64_t, uint64_t) { return 0; }	// only the display's twins ask: we have none

int nvc_accel_map(nvc_accel_conn *c, nvc_accel_bo *bo, uint64_t off, uint64_t va, uint64_t size, uint32_t kind) {
	if (kind) return AGPU_ENOSYS;
	if (!c || !bo || ((off | va | size) & (PAGE - 1)) || !size || va >= SPACE || size > SPACE - va) return AGPU_EINVAL;
	if (off / PAGE > bo->pages || size / PAGE > bo->pages - off / PAGE) return AGPU_EINVAL;
	IOLockLock(g.lock);
	int rc = AGPU_EINVAL;
	if (!g.core || lost() || c->left) rc = AGPU_ENODEV;
	else if (c->client) {
		rc = fromG9(g9Map(g.core, c->client, va, bo->bus + off / PAGE, size / PAGE, bo->flags));
		if (!rc) bo->reached = true;
	}
	IOLockUnlock(g.lock);
	return rc;
}

int nvc_accel_unmap(nvc_accel_conn *c, uint64_t va, uint64_t size) {
	if (!c || ((va | size) & (PAGE - 1)) || !size || va >= SPACE || size > SPACE - va) return AGPU_EINVAL;
	IOLockLock(g.lock);
	c->holding++;
	int rc;
	uint64_t waited = 0, last = mk_now_ns(), limit = g.unmapNs;
	bool aborting = false, changed = false;
	for (;;) {
		if (!g.core) {			// g9Stop ended all access, unless the chip did not answer
			rc = g.unsafe ? AGPU_ENODEV : AGPU_OK;
			break;
		}
		if (lost()) {
			rc = AGPU_ENODEV;
			break;
		}
		if (!c->client) {
			rc = AGPU_EINVAL;
			break;
		}
		const int r = g9TryUnmap(g.core, c->client, va, size / PAGE);
		changed |= refreshAll();
		if (r != G9_EAGAIN) {
			rc = fromG9(r);
			break;
		}
		kickLocked();
		if (!nap(STEP_US, !aborting)) {		// from here on a sleep that can't be aborted, or this would spin
			aborting = true;
			if (limit > waited + g.killedNs) limit = waited + g.killedNs;
		}
		const uint64_t t = mk_now_ns();
		if (!g.asleep) waited += t - last;
		last = t;
		if (waited > limit) giveUp(c);
	}
	c->holding--;
	changed |= refreshAll();
	wake();
	IOLockUnlock(g.lock);
	tell(changed);
	return rc;
}

int nvc_accel_sparse(nvc_accel_conn *, uint64_t, uint64_t, int) { return AGPU_ENOSYS; }

// ---- channels

int nvc_accel_chan_alloc(nvc_accel_conn *c, uint32_t runlist, const uint32_t *, const uint32_t *, uint32_t n, nvc_accel_chan **out) {
	if (out) *out = nullptr;
	if (!c || !out) return AGPU_EINVAL;
	// the render engine only, and there are no engine objects to make
	if (runlist != AGPU_ENGINE_RUNLIST_GR || n) return AGPU_ENOSYS;
	nvc_accel_chan *ch = static_cast<nvc_accel_chan *>(IOMallocZero(sizeof(nvc_accel_chan)));
	if (!ch) return AGPU_ENOMEM;
	IOLockLock(g.lock);
	int rc = AGPU_OK;
	if (!g.core || lost() || c->left || (c->client && g9Dead(c->client))) rc = AGPU_ENODEV;
	else if (!c->client) rc = AGPU_ENOTREADY;
	else {
		ch->conn = c;
		ch->next = c->chans;
		c->chans = ch;
	}
	IOLockUnlock(g.lock);
	if (rc) IOFree(ch, sizeof(*ch));
	else *out = ch;
	return rc;
}

void nvc_accel_chan_free(nvc_accel_conn *c, nvc_accel_chan *ch) {
	if (!c || !ch) return;
	IOLockLock(g.lock);
	pumpLocked();
	dropChan(c, ch);
	const bool changed = refreshAll();
	IOLockUnlock(g.lock);
	tell(changed);
}

// The client sleeps in 1 ms steps until there is room, and does not look whether its program is being killed: we do, and then say
// there is room, so that it goes on to push, which says no.
uint32_t nvc_accel_chan_room(nvc_accel_chan *ch) {
	if (!ch) return 0;
	IOLockLock(g.lock);
	nvc_accel_conn *c = ch->conn;
	uint32_t room = 0;
	if (g.core && c->client && !ch->error && ch->count < MARKS) room = g9Room(c->client) + 2;
	if (room && room < ROOM && !nap(STEP_US, true)) room = UINT32_MAX;
	IOLockUnlock(g.lock);
	return room;
}

int nvc_accel_chan_push(nvc_accel_chan *ch, const struct agpu_exec_push *p, uint32_t n, uint64_t *seq) {
	if (!ch || !seq || (n && !p) || n > G9_IDLE_ROOM) return AGPU_EINVAL;
	// Checked before anything is queued. A length is any multiple of 4 (the batch ends itself; it only serves the range check): the core
	// takes multiples of 8, and with the address 8 byte aligned the rounding stays inside the same page. No length may round to 0
	for (uint32_t i = 0; i < n; i++)
		if ((p[i].flags & ~uint32_t(AGPU_EXEC_PUSH_NO_PREFETCH)) || (p[i].va & 7) || (p[i].va_len & 3) || !p[i].va_len || p[i].va_len > UINT32_MAX - 7 ||
		    p[i].va >= SPACE || p[i].va_len > SPACE - p[i].va)
			return AGPU_EINVAL;
	IOLockLock(g.lock);
	nvc_accel_conn *c = ch->conn;
	int rc = AGPU_OK;
	const uint64_t start = mk_now_ns();
	for (;;) {
		if (!g.core || lost() || c->left || !c->client || g9Dead(c->client)) rc = AGPU_ENODEV;
		else if (c->holding || g9Room(c->client) < n || ch->count >= MARKS) {
			if (mk_now_ns() - start > g.pushNs || !nap(1000, true)) rc = AGPU_EBUSY;
			else continue;
		}
		break;
	}
	uint64_t job = 0;
	for (uint32_t i = 0; !rc && i < n; i += G9_JOB_BATCHES) {
		G9Batch b[G9_JOB_BATCHES];
		const uint32_t m = n - i < G9_JOB_BATCHES ? n - i : uint32_t(G9_JOB_BATCHES);
		for (uint32_t k = 0; k < m; k++) b[k] = G9Batch{p[i + k].va, (p[i + k].va_len + 7) & ~7u};
		// room and arguments are checked: it fails only if the client died or the chip was lost just now, and then
		// none of the jobs before runs either
		rc = fromG9(g9Submit(g.core, c->client, b, m, &job));
	}
	if (!rc) {
		const uint64_t value = ++ch->seq;
		if (n) {
			ch->marks[(ch->head + ch->count) % MARKS] = Mark{job, value};
			ch->count++;
		} else if (ch->count) {
			ch->marks[(ch->head + ch->count - 1) % MARKS].value = value;
		} else
			__atomic_store_n(&ch->completed, value, __ATOMIC_RELEASE);
		*seq = value;
	}
	const bool changed = refreshAll();
	kickLocked();
	IOLockUnlock(g.lock);
	tell(changed);
	return rc;
}

uint64_t nvc_accel_chan_completed(nvc_accel_chan *ch) { return __atomic_load_n(&ch->completed, __ATOMIC_ACQUIRE); }
int nvc_accel_chan_error(nvc_accel_chan *ch) { return (int)__atomic_load_n(&ch->error, __ATOMIC_ACQUIRE); }

void nvc_accel_chan_dump(nvc_accel_chan *ch, const char *why) {
	IOLockLock(g.lock);
	mk_log("gen9: channel %s: %llu of %llu finished, %u marks, error %u, connection %s", why, (unsigned long long)ch->completed,
	       (unsigned long long)ch->seq, ch->count, ch->error, ch->conn->left ? "given up" : "open");
	IOLockUnlock(g.lock);
}

void nvc_accel_set_notify(void (*fn)(void)) { __atomic_store_n(&g.notify, fn, __ATOMIC_RELEASE); }

}
