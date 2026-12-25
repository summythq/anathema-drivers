// The kext itself on the simulated chip, with a stand-in for the few parts of IOKit it uses: when it keeps its hands off, that it starts
// and ends in good order, and that it gives everything back. The kernel's threads run here when somebody waits for them.
// SPDX-License-Identifier: MIT
#define G9_HOST_TEST
#include "g9_sim.h"
#include <functional>
#include <memory>
#include <string>
#include <strings.h>
#ifdef __linux__
#include <sanitizer/lsan_interface.h>
#endif

static int failed, passed;
#define CHECK(x) do { if (x) passed++; else { failed++; printf("  FAILED %s:%d: %s\n", __func__, __LINE__, #x); } } while (0)
static G9Sim *sim; static G9Ops chip;
static std::map<std::string, std::string> props; static std::string logged;
static long heapLive, objects, locks, maps; static int dmaFail, heapFail, oddPages, together;
static std::map<std::string, uint32_t> bootArgs;
static std::function<void()> thread; static bool threadFails;

typedef uint64_t UInt64, AbsoluteTime; typedef uint32_t UInt32; typedef int32_t SInt32; typedef int IOReturn, wait_result_t; typedef void *thread_t; typedef uint64_t vm_size_t_;
enum { kIOReturnSuccess = 0, KERN_SUCCESS = 0, THREAD_UNINT = 0, THREAD_TIMED_OUT = 1, THREAD_AWAKENED = 0, kMillisecondScale = 1000000, kIODirectionInOut = 3, kIODMACommandOutputHost64 = 0,
	kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigRevisionID = 8, kIOPCIConfigBaseAddress0 = 0x10, kIOPCIConfigBaseAddress2 = 0x18 };
#define kernel_task nullptr
static void IOLog(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void IOLog(const char *f, ...) { char b[400]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); logged += b; }
static void *IOMalloc(size_t n) { if (heapFail && !--heapFail) return nullptr; heapLive++; return malloc(n); }
static void IOFree(void *p, size_t) { heapLive--; free(p); }
static void IOSleep(uint32_t ms) { chip.delay(chip.ctx, ms * 1000); }
static void IODelay(uint32_t us) { chip.delay(chip.ctx, us); }
static void clock_get_uptime(uint64_t *t) { *t = chip.now(chip.ctx); }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, AbsoluteTime *t) { *t = chip.now(chip.ctx) + (uint64_t)n * scale; }
struct IOLock { int held; };
static IOLock *IOLockAlloc() { locks++; return new IOLock{0}; }
static void IOLockFree(IOLock *l) { CHECK(!l->held); locks--; delete l; }
static void IOLockLock(IOLock *l) { CHECK(!l->held); l->held = 1; }
static void IOLockUnlock(IOLock *l) { CHECK(l->held); l->held = 0; }
static void IOLockWakeup(IOLock *l, void *, bool) { CHECK(l->held); }
static void runThread() { auto t = std::move(thread); thread = nullptr; if (t) t(); }
static int IOLockSleep(IOLock *l, void *, int) { l->held = 0; CHECK(thread != nullptr); if (!thread) exit(1); runThread(); l->held = 1; return THREAD_AWAKENED; }
static int IOLockSleepDeadline(IOLock *l, void *, AbsoluteTime, int) { CHECK(l->held); return THREAD_TIMED_OUT; }
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *c, thread_t *t) { if (threadFails) return 5; *t = nullptr; thread = [=] { f(c, 0); }; return KERN_SUCCESS; }
static void thread_deallocate(thread_t) {} static thread_t current_thread() { return nullptr; } static void thread_terminate(thread_t) {}
static bool PE_parse_boot_argn(const char *n, void *v, int) { auto i = bootArgs.find(n); if (i == bootArgs.end()) return false; *(uint32_t *)v = i->second; return true; }

struct OSObject { int refs = 1; OSObject() { objects++; } virtual ~OSObject() { objects--; } virtual void free() { delete this; } void retain() { refs++; } void release() { CHECK(refs > 0); if (!--refs) free(); } };
#define OSDynamicCast(T, x) dynamic_cast<T *>(x)
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
#define OSDeclareDefaultStructors(C)
#define OSDefineMetaClassAndStructors(C, S)
struct IOService : OSObject {
	int stops = 0;
	virtual IOService *probe(IOService *, SInt32 *) { return this; } virtual bool start(IOService *) { return true; } virtual void stop(IOService *) { stops++; }
	void registerService() {} void setProperty(const char *k, const char *v) { props[k] = v; }
};
struct IOMemoryMap : OSObject { uint64_t len; IOMemoryMap(uint64_t n) : len(n) { maps++; } ~IOMemoryMap() { maps--; } uint64_t getLength() { return len; } uint64_t getVirtualAddress() { return 0x1000; } };
struct IODeviceMemory { uint64_t len; uint64_t getLength() { return len; } };
struct IOPCIDevice : IOService {
	uint16_t vendor = 0x8086, device = 0x5917, gmch = 3 << 6; uint8_t rev = 7; uint64_t regs = 16 << 20; IODeviceMemory ap{256 << 20}; int touched = 0;
	uint16_t configRead16(int o) { return o == 0 ? vendor : o == 2 ? device : gmch; } uint8_t configRead8(int) { return rev; }
	void setMemoryEnable(bool) { touched++; } void setBusMasterEnable(bool) { touched++; }
	IOMemoryMap *mapDeviceMemoryWithRegister(int) { return new IOMemoryMap(regs); } IODeviceMemory *getDeviceMemoryWithRegister(int) { return ap.len ? &ap : nullptr; }
};
struct IOBufferMemoryDescriptor : OSObject {
	G9Mem m = {};
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(void *, int, uint64_t n, uint64_t mask)
	{
		CHECK(mask == 0x7ffffff000ull); if (dmaFail && !--dmaFail) return nullptr;
		auto *d = new IOBufferMemoryDescriptor; if (!chip.alloc(chip.ctx, (uint32_t)(n >> 12), &d->m)) { delete d; return nullptr; }
		if (together) {         // memory in one piece, as it often is right after a start
			static uint64_t next = 0x4000000000ull;
			for (uint32_t i = 0; i < d->m.pages; i++) { uint8_t *host = sim->mem[d->m.bus[i]]; sim->mem.erase(d->m.bus[i]); d->m.bus[i] = next; sim->mem[next] = host; next += 4096; }
			next += 8192;
		}
		return d;
	}
	~IOBufferMemoryDescriptor() { if (m.cpu) chip.free(chip.ctx, &m); } void *getBytesNoCopy() { return m.cpu; }
};
struct IODMACommand : OSObject {
	enum { kMapped = 0 }; struct Segment64 { UInt64 fIOVMAddr, fLength; }; IOBufferMemoryDescriptor *md = nullptr;
	static IODMACommand *withSpecification(int, int bits, uint64_t, int, uint64_t, uint32_t align) { CHECK(bits == 39 && align == 4096); if (dmaFail && !--dmaFail) return nullptr; return new IODMACommand; }
	~IODMACommand() { CHECK(!md); }
	IOReturn setMemoryDescriptor(IOBufferMemoryDescriptor *d) { if (dmaFail && !--dmaFail) return 1; md = d; d->retain(); return 0; } IOReturn clearMemoryDescriptor() { OSSafeReleaseNULL(md); return 0; }
	IOReturn gen64IOVMSegments(UInt64 *at, Segment64 *s, UInt32 *n)     // as many pages as lie side by side, like the real one
	{
		CHECK(*n == 1); if (dmaFail && !--dmaFail) return 1;
		uint32_t i = (uint32_t)(*at >> 12), k = 1; while (i + k < md->m.pages && md->m.bus[i + k] == md->m.bus[i] + ((uint64_t)k << 12)) k++;
		s->fIOVMAddr = md->m.bus[i] + (oddPages ? 512 : 0); s->fLength = (uint64_t)k << 12; *at += s->fLength; return 0;
	}
};
static uint32_t bar32(volatile uint8_t *, uint32_t r) { return chip.rd(chip.ctx, r); }
static void bar32(volatile uint8_t *, uint32_t r, uint32_t v) { chip.wr(chip.ctx, r, v); }
static uint64_t bar64(volatile uint8_t *, uint32_t r) { return chip.rdPte(chip.ctx, (r - (8 << 20)) / 8); }
static void bar64(volatile uint8_t *, uint32_t r, uint64_t v) { chip.wrPte(chip.ctx, (r - (8 << 20)) / 8, v); }
#include "../AnathemaGen9.cpp"

struct Pc {
	std::unique_ptr<G9Sim> s{new G9Sim}; IOPCIDevice *pci = new IOPCIDevice; AnathemaGen9 *k = new AnathemaGen9; long h = heapLive;
	Pc() { sim = s.get(); chip = s->ops(); props.clear(); logged.clear(); bootArgs = {{"anxgen9", 1}}; thread = nullptr; dmaFail = heapFail = oddPages = together = 0; threadFails = false; }
	bool taken() { SInt32 score = 0; return k->probe(pci, &score) != nullptr; }
	void end(bool given = true)
	{
		k->release(); pci->release();
		CHECK(objects == 0 || !given); CHECK(locks == 0 && maps == 0); CHECK(heapLive == h || !given); CHECK((s->allocs == 0 && s->violations == 0) || !given);
		objects = 0; heapLive = h;
	}
};
static void handsOff()
{
	{ Pc p; bootArgs.clear(); CHECK(!p.taken()); CHECK(logged.empty() && !p.pci->touched); p.end(); }
	{ Pc p; bootArgs["anxgen9"] = 0; CHECK(!p.taken()); CHECK(!p.pci->touched); p.end(); }
	{ Pc p; p.pci->device = 0x0412; CHECK(!p.taken()); CHECK(!p.pci->touched); CHECK(logged.find("hands off") != std::string::npos); p.end(); }
	{ Pc p; p.pci->vendor = 0x10de; CHECK(!p.taken()); p.end(); }
	for (int i = 0; i < 4; i++) {
		Pc p; if (i == 0) p.pci->regs = 2 << 20; if (i == 1) p.pci->ap.len = 0; if (i == 2) p.pci->gmch = 0; if (i == 3) p.pci->ap.len = 4ull << 30;
		const auto was = p.s->reg; CHECK(p.taken() && !p.k->start(p.pci)); CHECK(!thread && p.s->reg == was); CHECK(logged.find("not as expected") != std::string::npos); p.end();
	}
}
static void wholeTest(int inOnePiece)
{
	Pc p; together = inOnePiece; CHECK(p.taken() && p.k->start(p.pci)); CHECK(props["Test"] == "waiting"); CHECK(thread != nullptr);
	runThread(); CHECK(props["Test"] == "all of it holds"); CHECK(props["Test line 00"].find("Graphics 620") != std::string::npos);
	bool ends = false; for (auto &x : props) ends |= x.second.find("ALL OF IT HOLDS") == 0; CHECK(ends);
	p.k->stop(p.pci); p.end();
}
static void stopped()                           // taken away while it still waits, and in the middle of its test
{
	{ Pc p; CHECK(p.k->start(p.pci)); p.k->stop(p.pci); CHECK(props["Test"] == "waiting"); CHECK(!thread); p.end(); }
	{ Pc p; threadFails = true; CHECK(!p.k->start(p.pci)); p.end(); }
}
static void badChips()
{
	{ Pc p; p.s->wakes = false; CHECK(p.k->start(p.pci)); runThread(); CHECK(props["Test"] == "FAILED"); p.k->stop(p.pci); p.s->violations = 0; p.end(); }
	{
#ifdef __linux__
		__lsan::ScopedDisabler kept;            // it keeps memory on purpose, the chip may still write to it
#endif
		Pc p; p.s->resetWorks = false; CHECK(p.k->start(p.pci)); runThread(); CHECK(props["Test"] == "FAILED"); p.k->stop(p.pci); CHECK(p.s->allocs > 0); p.end(false);	// it may still write there: kept for good
	}
	{ Pc p; oddPages = 1; CHECK(p.k->start(p.pci)); runThread(); CHECK(props["Test"] == "FAILED"); CHECK(logged.find("memory in 0 of") != std::string::npos); p.k->stop(p.pci); p.s->violations = 0; p.end(); }
}
static void noMemory()
{
	for (int i = 1; i < 90; i++) { Pc p; dmaFail = i; if (p.k->start(p.pci)) { runThread(); CHECK(props["Test"] == "FAILED"); dmaFail = 0; p.k->stop(p.pci); } p.s->violations = 0; p.end(); if (failed) { printf("  at %d\n", i); break; } }
	for (int i = 1; i < 60; i++) { Pc p; heapFail = i; if (p.k->start(p.pci)) { runThread(); CHECK(props["Test"] == "FAILED"); heapFail = 0; p.k->stop(p.pci); } p.s->violations = 0; p.end(); if (failed) { printf("  heap at %d\n", i); break; } }
}
int main()
{
	handsOff(); wholeTest(0); wholeTest(1); stopped(); badChips(); noMemory();
	printf("%s kext: %d checks, %d failed\n", failed ? "FAILED" : "ok    ", passed + failed, failed);
	return failed != 0;
}
