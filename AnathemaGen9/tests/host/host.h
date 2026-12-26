// The build machine under accel_g9 and the shared user client: the IOKit stand-ins of the public sources (NVClean/tools/clientcheck,
// kern.h, adapted by run.sh into the build folder), implemented with pthreads, and the simulated chip behind one mutex with the core's
// worker thread. Used by accel_test.cpp and client_test.cpp.
// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <unistd.h>
#include <mach/mach_time.h>		// the host's own, before kern.h renames task_t
#define private public		// program memory is registered with the model, which has no call for that
#include "g9_sim.h"
#undef private
#include "kern.h"
#include "mk.h"
#include "../accel_g9.h"

namespace host {

extern std::atomic<int> fails;
extern std::atomic<long> allocs, buffers;		// kernel allocations and buffer descriptors alive
extern thread_local std::atomic<bool> *killed;	// this thread's program is being killed, once true

#define CHECK(x) do { if (!(x)) { if (host::fails++ < 30) printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

// The chip, the core on it attached to accel_g9, and the worker thread. Everything the model does happens under `m`.
struct Machine {
	g9sim::Chip chip;
	std::recursive_mutex m;
	G9Ops ops;
	G9 *core = nullptr;
	std::thread pump;
	std::atomic<bool> stopping{false};
	std::atomic<int> sleepWant{0};		// 1 sleep, 2 wake: done by the worker, as the kext's does
	uint32_t step = 200;				// us of the chip's time that pass at every look at its clock

	explicit Machine(const g9sim::Config &c = g9sim::Config());
	~Machine();
	bool start(uint64_t limitMs = 100);
	int stop();							// ends the worker and detaches; g9Stop's result
	void power(int want);				// and waits for it
	uint64_t count(const char *k) { std::lock_guard<std::recursive_mutex> l(m); return chip.count(k); }
	g9sim::Buf page() { std::lock_guard<std::recursive_mutex> l(m); return chip.page(); }
	void release(uint64_t bus) { std::lock_guard<std::recursive_mutex> l(m); chip.release(bus); }
	uint32_t peek(const uint32_t *p) { std::lock_guard<std::recursive_mutex> l(m); return *p; }
	void poke(uint32_t *p, uint32_t v) { std::lock_guard<std::recursive_mutex> l(m); *p = v; }
	// every complaint of the model and everything left behind fails
	void verify(bool lost = false);
};
extern Machine *machine;				// where the stand-in's buffers register their pages

void bootArg(const char *name, uint64_t value);

}
