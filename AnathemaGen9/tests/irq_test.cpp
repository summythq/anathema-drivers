// The completion interrupt's owner (kext/irq_line.cpp) and accel_g9's part of it (order, step, power source), on a core of a few lines:
// no chip is modelled, the line's registers are a table.
// SPDX-License-Identifier: MIT
#include "irq_fake.h"
#include "accel_g9.h"
#include "irq_line.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL  line %d: %s\n", __LINE__, #x); fails++; } } while (0)

uint64_t nowNs() { return (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count(); }

}

// ---- the kernel -------------------------------------------------------------------------------------------------------------
struct IOLock { std::mutex m; std::condition_variable_any c; };
IOLock *IOLockAlloc(void) { return new IOLock; }
void IOLockLock(IOLock *l) { l->m.lock(); }
void IOLockUnlock(IOLock *l) { l->m.unlock(); }
void IOLockWakeup(IOLock *l, void *, bool) { l->c.notify_all(); }
int IOLockSleepDeadline(IOLock *l, void *, uint64_t d, int)
{
	const uint64_t now = nowNs();
	if (d > now) l->c.wait_for(l->m, std::chrono::nanoseconds(d - now));
	return THREAD_AWAKENED;
}
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = nowNs() + (uint64_t)n * scale; }
extern "C" uint64_t mk_now_ns(void) { return nowNs(); }
extern "C" void mk_log(const char *, ...) {}

// ---- the core ---------------------------------------------------------------------------------------------------------------
struct G9 {
	std::atomic<bool> stopped{false}, asleep{false}, lost{false}, idle{false};
	std::atomic<uint64_t> interrupts{0};
	std::atomic<int> handlerCalls{0};
	std::string order;			// what was asked of it, in order
	int batteryCalls = 0;
	bool battery = false;
};
struct G9Client {};

static void said(G9 *h, const char *what);
const G9Chip *g9Probe(uint16_t) { return nullptr; }
int g9Stop(G9 *h);
void g9Pump(G9 *) {}
bool g9Idle(const G9 *h) { return h->idle; }
bool g9Lost(const G9 *h) { return h->lost; }
void g9GetStats(const G9 *h, G9Stats *out) { *out = G9Stats{}; out->interrupts = h->interrupts; }
void g9GetInfo(G9 *, G9Info *out) { *out = G9Info{}; }
G9Client *g9Open(G9 *, int *) { return nullptr; }
void g9Leave(G9 *, G9Client *) {}
int g9TryClose(G9 *, G9Client *) { return G9_OK; }
int g9Map(G9 *, G9Client *, uint64_t, const uint64_t *, uint64_t, uint32_t) { return G9_OK; }
int g9TryUnmap(G9 *, G9Client *, uint64_t, uint64_t) { return G9_OK; }
uint32_t g9Room(const G9Client *) { return 1024; }
int g9Submit(G9 *, G9Client *, const G9Batch *, uint32_t, uint64_t *) { return G9_OK; }
uint64_t g9Finished(const G9Client *) { return 0; }
bool g9Dead(const G9Client *) { return false; }
void g9SetBattery(G9 *h, bool b) { h->batteryCalls++; h->battery = b; }

// ---- the line's means: registers in a table, a handler that can be held inside --------------------------------------------------
namespace {

struct Rig {
	G9 core;
	g9irq::Line line{};
	std::map<uint32_t, uint32_t> reg;
	std::mutex m;				// of reg, writes and order
	std::vector<std::pair<uint32_t, uint32_t>> writes;
	std::atomic<bool> hold{false}, held{false}, registered{true}, enabled{false}, result{true};
	std::atomic<int> wakes{0}, afterStop{0};
	int says[g9irq::WHYS] = {};
	uint32_t saidReg = 0;
	explicit Rig()
	{
		line.h = g9irq::Host{
			this,
			[](void *c, uint32_t r) { Rig *x = static_cast<Rig *>(c); std::lock_guard<std::mutex> l(x->m); return x->reg[r]; },
			[](void *c, uint32_t r, uint32_t v) {
				Rig *x = static_cast<Rig *>(c);
				if (x->core.stopped) x->afterStop++;
				std::lock_guard<std::mutex> l(x->m);
				x->writes.push_back({r, v});
				x->reg[r] = v;
			},
			[](void *c) {
				Rig *x = static_cast<Rig *>(c);
				x->core.handlerCalls++;
				if (x->core.stopped) x->afterStop++;
				x->held = true;
				while (x->hold) usleep(100);
				// still inside, after whoever began to stop has had its time
				if (x->core.stopped) x->afterStop++;
				x->held = false;
				return x->result.load();
			},
			[](void *c) { static_cast<Rig *>(c)->wakes++; accel_g9_irq_wake(); },
			[](void *) { usleep(100); },
			[](void *c) { static_cast<Rig *>(c)->enabled = true; said(&static_cast<Rig *>(c)->core, "enable "); },
			[](void *c) { static_cast<Rig *>(c)->enabled = false; said(&static_cast<Rig *>(c)->core, "disable "); },
			[](void *c) { static_cast<Rig *>(c)->registered = false; said(&static_cast<Rig *>(c)->core, "remove "); },
			[](void *c, g9irq::Why why, uint32_t r, uint32_t) { static_cast<Rig *>(c)->says[why]++; static_cast<Rig *>(c)->saidReg = r; },
		};
	}
	uint32_t master() { std::lock_guard<std::mutex> l(m); return reg[g9irq::MASTER]; }
	size_t written() { std::lock_guard<std::mutex> l(m); return writes.size(); }
	void set(uint32_t r, uint32_t v) { std::lock_guard<std::mutex> l(m); reg[r] = v; }
};

// ---- the tests ----------------------------------------------------------------------------------------------------------------
// every enable behind the master, one at a time: nothing is written. The list is this test's own, from HARDWARE.md 18
void another_enable()
{
	const uint32_t regs[] = {0x4431C, 0x4432C, 0x4433C, 0x4440C, 0x4441C, 0x4442C, 0x4444C, 0x4446C, 0x4448C, 0x444EC, 0xC400C};
	for (uint32_t r : regs)
		for (uint32_t v : {1u, 0x80000000u, 0xFFFFFFFFu}) {
			Rig x;
			x.set(r, v);
			CHECK(g9irq::arm(&x.line) == g9irq::ENABLED_ELSEWHERE && x.written() == 0 && !x.line.armed);
			CHECK(x.says[g9irq::ENABLED_ELSEWHERE] == 1 && x.saidReg == r);
			CHECK(g9irq::arm(&x.line) == g9irq::ENABLED_ELSEWHERE && x.says[g9irq::ENABLED_ELSEWHERE] == 1);	// said once
		}
	for (uint32_t v : {0x10000u, 0x80000000u}) {		// the blitter's half
		Rig x;
		x.set(0x4430C, v);
		CHECK(g9irq::arm(&x.line) == g9irq::ENABLED_ELSEWHERE && x.written() == 0);
	}
	Rig mute;
	mute.set(g9irq::MASTER, 0xFFFFFFFF);
	CHECK(g9irq::arm(&mute.line) == g9irq::MASTER_MUTE && mute.written() == 0);
	Rig ours;
	ours.set(0x4430C, 0x110);				// the render engine's own, the core's
	CHECK(g9irq::arm(&ours.line) == g9irq::ARMED);
	g9irq::disarm(&ours.line);
}

void master_bit()
{
	for (uint32_t found : {0u, 0x80000000u, 0x00010001u, 0x80010000u}) {
		Rig x;
		x.set(g9irq::MASTER, found);
		CHECK(g9irq::arm(&x.line) == g9irq::ARMED);
		CHECK(x.writes.size() == 1 && x.writes[0] == std::make_pair(g9irq::MASTER, 0x80000000u));
		x.writes.clear();
		g9irq::handle(&x.line);
		CHECK(x.writes.size() == 2 && x.writes[0] == std::make_pair(g9irq::MASTER, 0u) &&
		      x.writes[1] == std::make_pair(g9irq::MASTER, 0x80000000u));
		CHECK(x.core.handlerCalls == 1 && x.wakes == 1);
		x.result = false;
		g9irq::handle(&x.line);
		CHECK(x.master() == 0x80000000u && x.wakes == 1);		// not ours: on again, nobody woken
		g9irq::disarm(&x.line);
		CHECK(x.master() == (found & 0x80000000u));
		const size_t n = x.written();
		g9irq::handle(&x.line);					// a late call touches nothing
		g9irq::disarm(&x.line);
		CHECK(x.written() == n && x.core.handlerCalls == 2);
	}
}

void strangers()
{
	Rig x;
	CHECK(g9irq::arm(&x.line) == g9irq::ARMED);
	x.result = false;
	for (uint32_t i = 0; i < g9irq::STRANGERS - 1; i++) g9irq::handle(&x.line);
	x.result = true;
	g9irq::handle(&x.line);			// one of ours in between: from the start again
	x.result = false;
	for (uint32_t i = 0; i < g9irq::STRANGERS - 1; i++) g9irq::handle(&x.line);
	CHECK(!g9irq::storm(&x.line) && x.master() == 0x80000000u);
	g9irq::handle(&x.line);
	CHECK(g9irq::storm(&x.line) && x.master() == 0 && !x.line.armed);
	const int calls = x.core.handlerCalls;
	g9irq::handle(&x.line);
	CHECK(x.core.handlerCalls == calls);
	g9irq::disarm(&x.line);
	CHECK(x.master() == 0 && g9irq::arm(&x.line) == g9irq::STORM);		// for good
}

// a rig's core attached to accel_g9, its line registered
struct Attached : Rig {
	Attached()
	{
		const AccelG9Info info = {0x8086, 0x3e92, 0, 0, 0, 2, 0, 0, 1ull << 30};
		accel_g9_attach(&core, &info);
		const AccelG9Line l = {&line, g9irq::lineOn, g9irq::lineOff, g9irq::lineGone};
		accel_g9_line(&l);
	}
};
Attached *current;

// The handler is inside (held) while another thread stops or sleeps: that waits, and the core is only touched after
void running_handler(bool stop)
{
	Attached x;
	current = &x;
	CHECK(x.line.on && x.enabled && x.master() == 0x80000000u);
	x.core.order.clear();
	x.hold = true;
	std::thread handler([&] { g9irq::handle(&x.line); });
	while (!x.held) usleep(100);
	std::atomic<bool> done{false};
	std::thread other([&] {
		if (stop) CHECK(accel_g9_detach() == G9_OK);
		else CHECK(accel_g9_sleep());
		done = true;
	});
	usleep(30000);
	CHECK(!done && !x.core.stopped && !x.core.asleep);		// waiting for the handler
	x.hold = false;
	handler.join();
	other.join();
	CHECK(x.afterStop == 0 && x.master() == 0);
	CHECK(x.core.order == (stop ? "disable remove stop " : "disable sleep "));
	const size_t n = x.written();
	const int calls = x.core.handlerCalls;
	g9irq::handle(&x.line);				// the system calls late
	CHECK(x.written() == n && x.core.handlerCalls == calls);
	if (stop) {
		CHECK(!x.registered);
		return;
	}
	// decided anew after the wake: as before, then with a display interrupt that came on meanwhile
	CHECK(x.registered && accel_g9_wake());
	CHECK(x.line.on && x.enabled && x.master() == 0x80000000u && x.core.order == "disable sleep wake enable ");
	CHECK(accel_g9_sleep());
	x.set(0x4440C, 1);
	const size_t before = x.written();
	CHECK(accel_g9_wake());
	CHECK(!x.line.on && !x.enabled && x.written() == before && x.says[g9irq::ENABLED_ELSEWHERE] == 1);
	CHECK(accel_g9_detach() == G9_OK && !x.registered && x.written() == before);
}

void lost_chip()
{
	Attached x;
	current = &x;
	x.core.lost = true;
	accel_g9_pump();
	CHECK(!x.line.on && !x.enabled && x.master() == 0);
	accel_g9_detach();
}

void step()
{
	Attached x;
	current = &x;
	CHECK(accel_g9_pump() && accel_g9_step() == 200);		// work, no interrupt yet
	x.core.interrupts = 1;
	CHECK(accel_g9_pump() && accel_g9_step() == 2000);
	x.core.interrupts = 5;
	accel_g9_pump();
	CHECK(accel_g9_step() == 2000);
	accel_g9_pump();						// a step without a new one
	CHECK(accel_g9_step() == 200);
	x.core.interrupts = 6;
	x.core.idle = true;
	CHECK(!accel_g9_pump() && accel_g9_step() == 200);		// nothing pending
	x.core.idle = false;
	// the sleep is as long as the step says (the machine may stretch it, never shorten it)
	x.core.interrupts = 7;
	accel_g9_pump();
	accel_g9_idle(true);				// eats the kick of attach
	uint64_t least = ~0ull;
	for (int i = 0; i < 5; i++) {
		const uint64_t t = nowNs();
		accel_g9_idle(true);
		least = std::min(least, nowNs() - t);
	}
	CHECK(least >= 1800000);
	accel_g9_pump();
	least = ~0ull;
	for (int i = 0; i < 20; i++) {
		const uint64_t t = nowNs();
		accel_g9_idle(true);
		least = std::min(least, nowNs() - t);
	}
	CHECK(least >= 150000 && least < 1500000);
	// the handler's wake ends a sleep, also one that has not begun
	accel_g9_irq_wake();
	uint64_t t = nowNs();
	accel_g9_idle(false);
	CHECK(nowNs() - t < 50000000);
	std::thread waker([] { usleep(10000); accel_g9_irq_wake(); });
	t = nowNs();
	accel_g9_idle(false);			// 100 ms without it
	CHECK(nowNs() - t < 80000000);
	waker.join();
	accel_g9_detach();
}

void power_source()
{
	G9 core;
	const AccelG9Info info = {0x8086, 0x3e92, 0, 0, 0, 2, 0, 0, 1ull << 30};
	accel_g9_attach(&core, &info);
	CHECK(core.batteryCalls == 1 && !core.battery);		// told at the start
	accel_g9_battery(false);
	CHECK(core.batteryCalls == 1);
	accel_g9_battery(true);
	accel_g9_battery(true);
	CHECK(core.batteryCalls == 2 && core.battery);
	accel_g9_detach();
	accel_g9_battery(false);				// no core: kept for the next
	accel_g9_battery(true);
	CHECK(core.batteryCalls == 2);
	G9 next;
	accel_g9_attach(&next, &info);
	CHECK(next.batteryCalls == 1 && next.battery);
	accel_g9_battery(false);
	CHECK(next.batteryCalls == 2 && !next.battery);
	accel_g9_detach();
}

}

static void said(G9 *h, const char *what) { h->order += what; }
int g9Stop(G9 *h)
{
	// what a real core frees: no handler may be inside, or reach it later
	if (current && &current->core == h && (current->line.inside || current->line.armed)) current->afterStop++;
	h->stopped = true;
	said(h, "stop ");
	return G9_OK;
}
bool g9Sleep(G9 *h)
{
	if (current && &current->core == h && (current->line.inside || current->line.armed)) current->afterStop++;
	h->asleep = true;
	said(h, "sleep ");
	return true;
}
bool g9Wake(G9 *h) { h->asleep = false; said(h, "wake "); return true; }
bool g9Interrupt(G9 *) { return false; }
void g9InterruptOff(G9 *) {}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	alarm(20);		// a wait without an end fails
	CHECK(accel_g9_init());
	another_enable();
	master_bit();
	strangers();
	running_handler(true);
	running_handler(false);
	lost_chip();
	step();
	current = nullptr;
	power_source();
	printf("irq_test: %d failures\n", fails);
	return fails != 0;
}
