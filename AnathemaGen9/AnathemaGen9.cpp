// AnathemaGen9: the kext around g9. So far it does one thing, and only if asked: with the boot argument anxgen9=1 it runs g9's proofs
// (g9_proof.h) once on the PC's own chip, says in the log and in the registry how that went, and lets go of the chip. No program can
// reach the engine through it yet, and nothing draws with it.
//
// Without the argument, or on a chip that g9 doesn't know, it touches nothing. The test has a thread of its own and starts late, so that
// the system comes up whatever the chip does. Nothing guards the memory from a chip here as an IOMMU does under Linux: a fault of ours
// can crash the PC. That is why the vfio program (tests/g9_vfio.cpp) comes first.
// SPDX-License-Identifier: MIT
#ifndef G9_HOST_TEST
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
static inline uint32_t bar32(volatile uint8_t *b, uint32_t r) { return *(volatile uint32_t *)(b + r); }
static inline void bar32(volatile uint8_t *b, uint32_t r, uint32_t v) { *(volatile uint32_t *)(b + r) = v; }
static inline uint64_t bar64(volatile uint8_t *b, uint32_t r) { return *(volatile uint64_t *)(b + r); }
static inline void bar64(volatile uint8_t *b, uint32_t r, uint64_t v) { *(volatile uint64_t *)(b + r) = v; }
#endif
#include "g9_proof.h"

#define LOG(f, ...) IOLog("AnathemaGen9: " f "\n", ##__VA_ARGS__)
enum : uint32_t { REGS_NEEDED = 16 << 20, GGTT_AT = 8 << 20, GMCH_CTL = 0x50, WAIT_MS = 20000 };

struct Pages { IOBufferMemoryDescriptor *md; IODMACommand *dma; };

class AnathemaGen9 : public IOService {
	OSDeclareDefaultStructors(AnathemaGen9)
	IOPCIDevice *pci = nullptr;
	IOMemoryMap *map = nullptr;
	volatile uint8_t *bar = nullptr;
	g9proof::Proof *proof = nullptr;
	IOLock *lock = nullptr;                         // for the two below
	bool running = false, quit = false;
	int lines = 0;

	static uint32_t rd(void *c, uint32_t r) { return bar32(((AnathemaGen9 *)c)->bar, r); }
	static void wr(void *c, uint32_t r, uint32_t v) { bar32(((AnathemaGen9 *)c)->bar, r, v); }
	static uint64_t rdPte(void *c, uint32_t e) { return bar64(((AnathemaGen9 *)c)->bar, GGTT_AT + e * 8); }
	static void wrPte(void *c, uint32_t e, uint64_t v) { bar64(((AnathemaGen9 *)c)->bar, GGTT_AT + e * 8, v); }
	static uint64_t now(void *) { uint64_t t, n; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &n); return n; }
	static void delay(void *, uint32_t us) { if (us >= 1000) IOSleep((us + 999) / 1000); else IODelay(us); }
	static void *heap(void *, size_t n) { void *p = IOMalloc(n); if (p) bzero(p, n); return p; }
	static void unheap(void *, void *p, size_t n) { IOFree(p, n); }
	static bool allocPages(void *, uint32_t n, G9Mem *m)
	{
		const uint64_t bytes = (uint64_t)n << 12;
		Pages *p = (Pages *)heap(nullptr, sizeof *p);
		m->bus = (uint64_t *)heap(nullptr, n * sizeof(uint64_t)); m->pages = n; m->handle = p;
		// below 2^39, which is all that the chip's tables can name
		if (p && m->bus && (p->md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, bytes, 0x7ffffff000ull))) {
			m->cpu = p->md->getBytesNoCopy(); bzero(m->cpu, bytes);
			p->dma = IODMACommand::withSpecification(kIODMACommandOutputHost64, 39, 0, IODMACommand::kMapped, 0, 4096);
			if (p->dma && p->dma->setMemoryDescriptor(p->md) == kIOReturnSuccess) {
				uint32_t i = 0;
				for (UInt64 at = 0; at < bytes;) {
					IODMACommand::Segment64 s; UInt32 one = 1; const UInt64 was = at;
					if (p->dma->gen64IOVMSegments(&at, &s, &one) != kIOReturnSuccess || !one || at <= was || (s.fIOVMAddr | s.fLength) & 4095 || (s.fIOVMAddr + s.fLength) >> 39) break;
					for (uint64_t o = 0; o < s.fLength && i < n; o += 4096) m->bus[i++] = s.fIOVMAddr + o;
				}
				if (i == n) return true;
				LOG("memory in %u of %u pages", i, n);
			}
		}
		freePages(nullptr, m);
		return false;
	}
	static void freePages(void *, G9Mem *m)
	{
		Pages *p = (Pages *)m->handle;
		if (p) {
			if (p->dma) { p->dma->clearMemoryDescriptor(); p->dma->release(); }
			if (p->md) p->md->release();
			IOFree(p, sizeof *p);
		}
		if (m->bus) IOFree(m->bus, m->pages * sizeof(uint64_t));
		bzero(m, sizeof *m);
	}
	static void log(void *, const char *f, ...) __attribute__((format(printf, 2, 3)))
	{
		char b[200]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
		LOG("%s", b);
	}
	static void line(void *c, const char *l)
	{
		AnathemaGen9 *me = (AnathemaGen9 *)c; char k[24];
		LOG("%s", l);
		if (me->lines < 100) { snprintf(k, sizeof k, "Test line %02d", me->lines++); me->setProperty(k, l); }  // the log's own memory is small
	}
	void test()
	{
		IOLockLock(lock);                       // late: the desktop comes first. stop() ends the wait
		AbsoluteTime until; clock_interval_to_deadline(WAIT_MS, kMillisecondScale, &until);
		while (!quit && IOLockSleepDeadline(lock, &quit, until, THREAD_UNINT) != THREAD_TIMED_OUT) { }
		const bool go = !quit;
		IOLockUnlock(lock);
		if (go) {
			LOG("the test starts. If the PC stops now, take anxgen9=1 out again");
			setProperty("Test", "running");
			const int bad = proof->run(1);
			setProperty("Test", bad ? "FAILED" : "all of it holds");
		}
		IOLockLock(lock); running = false; IOLockWakeup(lock, &running, false); IOLockUnlock(lock);
	}
	static void entry(void *c, wait_result_t) { ((AnathemaGen9 *)c)->test(); ((AnathemaGen9 *)c)->release(); thread_terminate(current_thread()); }
public:
	IOService *probe(IOService *p, SInt32 *score) override
	{
		uint32_t on = 0;
		if (!PE_parse_boot_argn("anxgen9", &on, sizeof on) || on != 1) return nullptr;
		IOPCIDevice *d = OSDynamicCast(IOPCIDevice, p);
		if (!d || d->configRead16(kIOPCIConfigVendorID) != 0x8086) return nullptr;
		if (!g9Probe(d->configRead16(kIOPCIConfigDeviceID))) { LOG("8086:%04x isn't a chip this driver knows: hands off", d->configRead16(kIOPCIConfigDeviceID)); return nullptr; }
		return IOService::probe(p, score);
	}
	bool start(IOService *p) override
	{
		if (!IOService::start(p)) return false;
		pci = OSDynamicCast(IOPCIDevice, p);
		if (!pci || !(lock = IOLockAlloc())) { stop(p); return false; }
		pci->setMemoryEnable(true); pci->setBusMasterEnable(true);
		map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
		IODeviceMemory *aperture = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
		const uint32_t entries = g9GgttEntries(pci->configRead16(GMCH_CTL)), border = aperture ? (uint32_t)(aperture->getLength() >> 12) : 0;
		if (!map || map->getLength() < REGS_NEEDED || !border || border + 65536 > entries) {
			LOG("registers %llu bytes, %u table entries, aperture %u pages: not as expected, hands off", map ? (unsigned long long)map->getLength() : 0, entries, border);
			stop(p); return false;
		}
		bar = (volatile uint8_t *)map->getVirtualAddress();
		if (!(proof = (g9proof::Proof *)heap(nullptr, sizeof *proof))) { stop(p); return false; }
		proof->o = {this, rd, wr, rdPte, wrPte, now, delay, allocPages, freePages, heap, unheap, log};
		proof->cfg = {pci->configRead16(kIOPCIConfigDeviceID), pci->configRead8(kIOPCIConfigRevisionID), entries, border};
		proof->hangNs = 300000000; proof->line = line; proof->lineCtx = this;
		running = true; retain();               // the thread's own hold: stop() may be through before its last step
		thread_t t;
		if (kernel_thread_start(entry, this, &t) != KERN_SUCCESS) { running = false; release(); stop(p); return false; }
		thread_deallocate(t);
		LOG("%s: the test starts in %u s", g9Probe(proof->cfg.device)->name, (unsigned)WAIT_MS / 1000);
		setProperty("Test", "waiting");
		registerService();
		return true;
	}
	void stop(IOService *p) override
	{
		if (lock) {
			IOLockLock(lock); quit = true; IOLockWakeup(lock, &quit, false);
			while (running) IOLockSleep(lock, &running, THREAD_UNINT);
			IOLockUnlock(lock);
		}
		// if the chip didn't answer its reset, g9 has kept the pages that it may still write to, and nobody gives them back
		if (proof) { IOFree(proof, sizeof *proof); proof = nullptr; }
		bar = nullptr; OSSafeReleaseNULL(map);
		IOService::stop(p);
	}
	void free() override { if (lock) IOLockFree(lock); IOService::free(); }
};
OSDefineMetaClassAndStructors(AnathemaGen9, IOService)
