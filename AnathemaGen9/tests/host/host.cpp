// host.h's implementation. The stand-in calls follow NVClean/tools/clientcheck/clientcheck.cpp (MIT), without its models of the card.
// SPDX-License-Identifier: MIT
#include "host.h"
#include <cerrno>
#include <pthread.h>
#include <time.h>

namespace host {

std::atomic<int> fails{0};
std::atomic<long> allocs{0}, buffers{0};
thread_local std::atomic<bool> *killed;
Machine *machine;
static std::map<std::string, uint64_t> bootArgs;

void bootArg(const char *name, uint64_t value) { bootArgs[name] = value; }

#define OPS_LOCK(c) Machine &x = *static_cast<Machine *>(c); std::lock_guard<std::recursive_mutex> l(x.m)
static void opLog(void *c, const char *fmt, ...)
{
	OPS_LOCK(c);
	if (!x.chip.verbose) return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}
Machine::Machine(const g9sim::Config &c) : chip(c)
{
	ops = chip.ops;
	ops.ctx = this;
	ops.rd = [](void *c, uint32_t r) { OPS_LOCK(c); return x.chip.ops.rd(x.chip.ops.ctx, r); };
	ops.wr = [](void *c, uint32_t r, uint32_t v) { OPS_LOCK(c); x.chip.ops.wr(x.chip.ops.ctx, r, v); };
	ops.rdPte = [](void *c, uint32_t e) { OPS_LOCK(c); return x.chip.ops.rdPte(x.chip.ops.ctx, e); };
	ops.wrPte = [](void *c, uint32_t e, uint64_t v) { OPS_LOCK(c); x.chip.ops.wrPte(x.chip.ops.ctx, e, v); };
	ops.now = [](void *c) { OPS_LOCK(c); x.chip.idle(x.step); return x.chip.ops.now(x.chip.ops.ctx); };
	ops.delay = [](void *c, uint32_t us) { OPS_LOCK(c); x.chip.call(); x.chip.ops.delay(x.chip.ops.ctx, us); };
	ops.barrier = [](void *c) { OPS_LOCK(c); x.chip.ops.barrier(x.chip.ops.ctx); };
	ops.flush = [](void *c, const void *p, size_t n) { OPS_LOCK(c); x.chip.ops.flush(x.chip.ops.ctx, p, n); };
	ops.alloc = [](void *c, uint32_t n, G9Mem *m) { OPS_LOCK(c); return x.chip.ops.alloc(x.chip.ops.ctx, n, m); };
	ops.free = [](void *c, G9Mem *m) { OPS_LOCK(c); x.chip.ops.free(x.chip.ops.ctx, m); };
	ops.heap = [](void *c, size_t n) { OPS_LOCK(c); return x.chip.ops.heap(x.chip.ops.ctx, n); };
	ops.unheap = [](void *c, void *p, size_t n) { OPS_LOCK(c); x.chip.ops.unheap(x.chip.ops.ctx, p, n); };
	ops.log = opLog;
	chip.setFaultOk(true);
	machine = this;
}

bool Machine::start(uint64_t limitMs)
{
	G9Config cfg = chip.g9cfg();
	int err = 0;
	{
		std::lock_guard<std::recursive_mutex> l(m);
		chip.call();
	}
	core = g9Start(&ops, &cfg, &err);
	if (!core) {
		printf("  g9Start: %d\n", err);
		fails++;
		return false;
	}
	g9SetLimit(core, limitMs * 1000000);
	accel_g9_init();
	const AccelG9Info info = { 0x8086, cfg.device, 0x1028, 0x07a0, 0, 2, 0, cfg.revision, 32ull << 30 };
	accel_g9_attach(core, &info);
	stopping = false;
	pump = std::thread([this] {
		while (!stopping) {
			if (const int want = sleepWant.load()) {
				if (want == 1) accel_g9_sleep(); else accel_g9_wake();
				sleepWant = 0;
			}
			accel_g9_idle(accel_g9_pump());
		}
	});
	return true;
}

void Machine::power(int want)
{
	sleepWant = want;
	accel_g9_kick();
	while (sleepWant) usleep(100);
}

int Machine::stop()
{
	if (!core) return G9_OK;
	stopping = true;
	accel_g9_kick();
	pump.join();
	core = nullptr;
	return accel_g9_detach();
}

void Machine::verify(bool lost)
{
	std::lock_guard<std::recursive_mutex> l(m);
	if (!lost) {
		CHECK(chip.liveDma() == 0);
		CHECK(chip.liveHeap() == 0);
		CHECK(chip.engineIdle());
	}
	CHECK(chip.displayIntact());
	for (size_t i = 0; i < chip.violations.size() && i < 8; i++) printf("  chip: %s\n", chip.violations[i].c_str());
	CHECK(chip.violations.empty());
}

Machine::~Machine()
{
	stop();
	if (machine == this) machine = nullptr;
}

}

// ---- the kernel --------------------------------------------------------------------------------------------------------
using namespace host;

void *kern_alloc(size_t n)
{
	size_t *p = (size_t *)calloc(1, n + 16);
	p[0] = n;
	p[1] = 0x6b65726e;
	allocs++;
	return p + 2;
}
void kern_free(void *v, size_t n)
{
	size_t *p = (size_t *)v - 2;
	CHECK(v && p[1] == 0x6b65726e && p[0] == n);
	p[1] = 0;
	allocs--;
	free(p);
}
int copyin(user_addr_t from, void *to, size_t n)
{
	if (from < 4096) return EFAULT;
	memcpy(to, (void *)from, n);
	return 0;
}

static uint64_t nowNs()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
#ifndef __APPLE__
extern "C" uint64_t mach_absolute_time(void) { return nowNs(); }
#endif

struct IOLock { pthread_mutex_t m; pthread_cond_t c; };
static thread_local int held;

IOLock *IOLockAlloc(void)
{
	IOLock *l = (IOLock *)calloc(1, sizeof *l);
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
	pthread_mutex_init(&l->m, &a);
	pthread_cond_init(&l->c, nullptr);
	return l;
}
void IOLockFree(IOLock *l) { CHECK(!pthread_mutex_destroy(&l->m)); free(l); }
void IOLockLock(IOLock *l)
{
	if (pthread_mutex_lock(&l->m)) {
		printf("FAIL  a lock taken twice\n");
		abort();
	}
	held++;
}
void IOLockUnlock(IOLock *l) { CHECK(!pthread_mutex_unlock(&l->m)); held--; }
void IOLockWakeup(IOLock *l, void *, bool) { pthread_cond_broadcast(&l->c); }

// Sleeps end early and for nothing now and then, as callers must bear. An abortable one ends when the thread's program is killed
static bool waitFor(IOLock *l, uint64_t ns)
{
	timespec t;
#ifdef __APPLE__
	t = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
	return pthread_cond_timedwait_relative_np(&l->c, &l->m, &t) == 0;
#else
	clock_gettime(CLOCK_REALTIME, &t);
	ns += (uint64_t)t.tv_nsec;
	t.tv_sec += (time_t)(ns / 1000000000ull);
	t.tv_nsec = (long)(ns % 1000000000ull);
	return pthread_cond_timedwait(&l->c, &l->m, &t) == 0;
#endif
}
static bool abortNow(int how) { return how == THREAD_ABORTSAFE && killed && killed->load(); }
int IOLockSleep(IOLock *l, void *, int how)
{
	CHECK(held == 1);		// no second lock is kept over a wait
	if (abortNow(how)) return THREAD_INTERRUPTED;
	waitFor(l, 2000000);
	return abortNow(how) ? THREAD_INTERRUPTED : THREAD_AWAKENED;
}
int IOLockSleepDeadline(IOLock *l, void *, uint64_t deadline, int how)
{
	if (abortNow(how)) return THREAD_INTERRUPTED;
	const uint64_t now = nowNs();
	if (now >= deadline) return THREAD_TIMED_OUT;
	const uint64_t left = deadline - now;
	const bool woken = waitFor(l, left < 2000000 ? left : 2000000);
	if (abortNow(how)) return THREAD_INTERRUPTED;
	return !woken && nowNs() >= deadline ? THREAD_TIMED_OUT : THREAD_AWAKENED;
}
void IOSleep(unsigned ms) { usleep(ms * 20); }		// only bounded polls use it: faster here
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *d) { *d = nowNs() + (uint64_t)n * scale; }

// ---- memory descriptors; a buffer's pages are the simulated chip's to reach, at addresses of its own
static std::mutex physLock;
static std::unordered_map<uint64_t, uint64_t> physOf;	// this process's address of a page -> the chip's
uint64_t kern_phys(const void *p)
{
	std::lock_guard<std::mutex> l(physLock);
	auto i = physOf.find((uint64_t)p);
	return i == physOf.end() ? 1 : i->second;
}

IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t phys, uint64_t n, IOOptionBits, task_t)
{
	IOMemoryDescriptor *d = OSTypeAlloc(IOMemoryDescriptor);
	d->phys = phys;
	d->length = n;
	allocs++;
	return d;
}
IOMemoryDescriptor *IOMemoryDescriptor::forUser(const void *p, uint64_t n)
{
	IOMemoryDescriptor *d = withAddressRange(0, n, 0, TASK_NULL);
	d->bytes = (uint8_t *)p;
	return d;
}
void IOMemoryDescriptor::free() { CHECK(!prepared); allocs--; OSObject::free(); }

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(task_t, IOOptionBits, uint64_t n, uint64_t)
{
	IOBufferMemoryDescriptor *d = OSTypeAlloc(IOBufferMemoryDescriptor);
	n = (n + 4095) & ~4095ull;
	d->length = n;
	d->bytes = (uint8_t *)aligned_alloc(4096, n);
	memset(d->bytes, 0xa5, n);
	std::lock_guard<std::recursive_mutex> m(machine->m);
	std::lock_guard<std::mutex> l(physLock);
	for (uint64_t off = 0; off < n; off += 4096) {
		const uint64_t bus = machine->chip.newBus();
		g9sim::Page &p = machine->chip.pages[bus];
		p.host = d->bytes + off;
		p.alive = true;
		physOf[(uint64_t)d->bytes + off] = bus;
	}
	allocs++;
	buffers++;
	return d;
}
// the memory goes back: from now on the chip reaching it is a fault, and it must not be able to now
void IOBufferMemoryDescriptor::free()
{
	if (machine) {
		std::lock_guard<std::recursive_mutex> m(machine->m);
		std::lock_guard<std::mutex> l(physLock);
		for (uint64_t off = 0; off < length; off += 4096) {
			machine->chip.release(physOf[(uint64_t)bytes + off]);
			physOf.erase((uint64_t)bytes + off);
		}
	}
	::free(bytes);
	buffers--;
	IOMemoryDescriptor::free();
}

extern "C" {
uint64_t mk_now_ns(void) { return nowNs(); }
void mk_random(void *p, size_t n)
{
	static std::atomic<uint64_t> x{1};
	const uint64_t v[2] = { x++, 0x6e6f742072616e64ull };
	for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = ((const uint8_t *)v)[i % 16];
}
uint64_t mk_boot_arg(const char *name, uint64_t def)
{
	auto i = bootArgs.find(name);
	return i == bootArgs.end() ? def : i->second;
}
uint64_t mk_memory_size(void) { return 32ull << 30; }
void mk_stack_mark(void) {}
uint32_t mk_stack_low(void) { return 1; }
void mk_log(const char *fmt, ...)
{
	static const bool on = getenv("G9_SIM_LOG") != nullptr;
	if (!on) return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
void mk_trace_error(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	printf("  FAIL trace error: ");
	vprintf(fmt, ap);
	va_end(ap);
	puts("");
	fails++;
}
struct Start { mk_thread_fn *fn; void *arg; };
static void *threadMain(void *p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return nullptr; }
int mk_thread_start(mk_thread_fn *fn, void *arg)
{
	Start *s = (Start *)malloc(sizeof *s);
	pthread_t t;
	s->fn = fn;
	s->arg = arg;
	if (pthread_create(&t, nullptr, threadMain, s)) return -1;
	pthread_detach(t);
	return 0;
}
}
