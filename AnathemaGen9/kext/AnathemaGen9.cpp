// AnathemaGen9: the IOKit service around the Gen9 core and the shared GPU user client.
//
// Off unless the boot argument anxgen9 is 1, 2 or 3 (SPEC D3): else probe says no before it looks at the device. A worker thread
// (20 s after the start; with 3 at once, SPEC D8) first has the start note written (SPEC D7), then runs the proofs (g9_proof.h) once; their lines go to the log and the registry (AnathemaGen9Proofs). With anxgen9=2 and
// all of them passed it then starts the core for good and publishes the user client, for root's programs alone. The same thread is
// the core's pump (SPEC D5) and does sleep and wake, so that no power callback waits for the chip.
//
// The safe start (start_record.h) decides in every mode whether the chip is touched at all, and with anxgen9=3 whether the window
// server may use it besides root. start_wire.cpp connects it to this service, start_store.cpp does its disk work.
//
// The user client is gpuclient.cpp as it is, which lives on a class NVCleanGPU (kext.h): this service is one, renamed at compile time
// (build.sh) so that it can be loaded beside NVClean, and it defines what the client expects of the rest of that driver (mk.h's
// calls, the display's twins).
//
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <sys/kauth.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include "kext.h"
#include "scantwin.h"
#include "accel_g9.h"
#include "g9_border.h"
#include "g9_proof.h"
#include "g9_regs.h"
#include "irq_line.h"
#include "start_store.h"
#include "start_wire.h"

#ifndef G9_BUILD_ID
#define G9_BUILD_ID "unknown"
#endif

// ---- what the shared client's files take from the rest of their driver (mk.h) -----------------------------------------------
extern "C" {

void mk_log(const char *fmt, ...)
{
	char s[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	size_t n = strlen(s);
	while (n && s[n - 1] == '\n') s[--n] = 0;
	IOLog("anathema-gen9: %s\n", s);
}

void mk_trace_error(const char *fmt, ...)
{
	char s[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	IOLog("anathema-gen9: error: %s\n", s);
}

uint64_t mk_boot_arg(const char *name, uint64_t def)
{
	uint64_t v = 0;
	return PE_parse_boot_argn(name, &v, sizeof(v)) ? v : def;
}

uint64_t mk_now_ns(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

uint64_t mk_memory_size(void)
{
	uint64_t v = 0;
	size_t len = sizeof(v);
	return sysctlbyname("hw.memsize", &v, &len, nullptr, 0) == 0 ? v : 0;
}

void mk_random(void *buf, size_t n) { read_random(buf, (u_int)n); }
void mk_stack_mark(void) {}
uint32_t mk_stack_low(void) { return 0; }

struct ThreadStart { mk_thread_fn *fn; void *arg; };
static void threadMain(void *p, wait_result_t)
{
	const ThreadStart s = *(ThreadStart *)p;
	IOFree(p, sizeof(ThreadStart));
	s.fn(s.arg);
	thread_terminate(current_thread());
}

int mk_thread_start(mk_thread_fn *fn, void *arg)
{
	ThreadStart *s = (ThreadStart *)IOMallocZero(sizeof(*s));
	if (!s) return -1;
	s->fn = fn;
	s->arg = arg;
	thread_t t;
	if (kernel_thread_start(threadMain, s, &t) != KERN_SUCCESS) { IOFree(s, sizeof(*s)); return -1; }
	thread_deallocate(t);
	return 0;
}

}

// no display of ours shows surfaces
IOReturn scan_twin(const void *, uint32_t, uint32_t, nvc_accel_conn *, uint64_t, uint64_t, uint32_t, uint64_t *state)
{
	*state = 0;
	return kIOReturnUnsupported;
}
void scan_twin_gone(const void *) {}

// The client's threads run for ever once started (gpuclient_init): the code must stay
static bool clientThreads;
extern "C" kern_return_t anxg9_kmod_stop(kmod_info_t *, void *) { return clientThreads ? KERN_FAILURE : KERN_SUCCESS; }

// ---- G9Ops ------------------------------------------------------------------------------------------------------------
namespace {

constexpr uint32_t PAGE = 4096;

struct Hw {
	volatile uint8_t *bar;
	uint32_t entries, border;
	IOMapper *mapper;		// the system's translation for the device, or nullptr
};

struct Dma {
	IOBufferMemoryDescriptor *md;
	IODMACommand *cmd;
	uint64_t *bus;
};

uint32_t opRd(void *c, uint32_t reg)
{
	return reg < g9border::REGISTERS && !(reg & 3) ? *reinterpret_cast<volatile uint32_t *>(static_cast<Hw *>(c)->bar + reg) : 0xFFFFFFFF;
}
void opWr(void *c, uint32_t reg, uint32_t v)
{
	if (reg < g9border::REGISTERS && !(reg & 3)) *reinterpret_cast<volatile uint32_t *>(static_cast<Hw *>(c)->bar + reg) = v;
}
volatile uint64_t *pte(Hw *h, uint32_t e) { return reinterpret_cast<volatile uint64_t *>(h->bar + g9border::GTT_AT + 8ull * e); }
uint64_t opRdPte(void *c, uint32_t e)
{
	Hw *h = static_cast<Hw *>(c);
	return e < h->entries ? *pte(h, e) : 0;
}
// the last guard before the firmware's picture: nothing outside our part is written, whatever the core asks
void opWrPte(void *c, uint32_t e, uint64_t v)
{
	Hw *h = static_cast<Hw *>(c);
	if (h->border && e >= h->border && e - h->border < g9border::OURS && e < h->entries) *pte(h, e) = v;
	else mk_trace_error("the core wanted to write global entry %u: refused", e);
}
uint64_t opNow(void *) { return mk_now_ns(); }
void opDelay(void *, uint32_t us)
{
	if (us >= 1000) IOSleep((us + 999) / 1000);
	else IODelay(us);
}
void opBarrier(void *) { __asm__ volatile("mfence" ::: "memory"); }
void opFlush(void *, const void *p, size_t n)
{
	__asm__ volatile("mfence" ::: "memory");
	for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)63; a < (uintptr_t)p + n; a += 64)
		__asm__ volatile("clflush (%0)" :: "r"(a) : "memory");
	__asm__ volatile("mfence" ::: "memory");
}

void dmaDrop(Dma *d, uint32_t pages)
{
	if (d->cmd) {
		d->cmd->clearMemoryDescriptor();
		d->cmd->release();
	}
	if (d->md) d->md->release();
	if (d->bus) IOFree(d->bus, pages * sizeof(uint64_t));
	IOFree(d, sizeof(*d));
}

// write-back cached memory, its address as the chip sees it for every page
bool opAlloc(void *c, uint32_t pages, G9Mem *out)
{
	Hw *h = static_cast<Hw *>(c);
	const size_t bytes = (size_t)pages * PAGE;
	Dma *d = (Dma *)IOMallocZero(sizeof(Dma));
	if (!d) return false;
	d->bus = (uint64_t *)IOMallocZero(pages * sizeof(uint64_t));
	d->md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, bytes,
	                                                         (g9r::HAW_LIMIT - 1) & ~(uint64_t)(PAGE - 1));
	d->cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, PAGE, IODMACommand::kMapped, 0, 1, h->mapper);
	if (!d->bus || !d->md || !d->cmd || d->cmd->setMemoryDescriptor(d->md) != kIOReturnSuccess) {
		dmaDrop(d, pages);
		return false;
	}
	UInt64 off = 0;
	for (uint32_t i = 0; i < pages; i++) {
		IODMACommand::Segment64 s;
		UInt32 n = 1;
		if (d->cmd->gen64IOVMSegments(&off, &s, &n) != kIOReturnSuccess || n != 1 || s.fLength != PAGE) {
			dmaDrop(d, pages);
			return false;
		}
		d->bus[i] = s.fIOVMAddr;
	}
	bzero(d->md->getBytesNoCopy(), bytes);
	*out = G9Mem{d->md->getBytesNoCopy(), d->bus, pages, d};
	return true;
}
void opFree(void *, G9Mem *m) { dmaDrop(static_cast<Dma *>(m->handle), m->pages); }
void *opHeap(void *, size_t n) { return IOMallocZero(n); }
void opUnheap(void *, void *p, size_t n) { IOFree(p, n); }
void opLog(void *, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void opLog(void *, const char *fmt, ...)
{
	char s[240];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	for (char *e = s; *e; e++)
		if (*e == '\n') *e = 0;
	IOLog("anathema-gen9: core: %s\n", s);
}

constexpr uid_t WINDOWSERVER_UID = 88;
// on the PCI device with anxgen9=3, for AnathemaFB, whose open of the screen waits while it is pending
const char OFFER_KEY[] = "AnathemaGen9Offer";
// what the Metal layer opens when it finds no usable Vulkan device ('noVk'); no client comes of it
constexpr UInt32 NO_VULKAN_TYPE = 0x6e6f566b;
// what bringUp() came to: the proofs or g9Start failed; nothing further is done with the chip; the core runs
enum Brought { FAILED_PROOFS, NO_SERVICE, RUNS };
bool isWindowServer(int pid)
{
	char name[32] = {};
	proc_name(pid, name, sizeof(name));	// empty once the process is gone
	return !strcmp(name, "WindowServer");
}

// Is the machine on its battery? No power source (a desktop PC, or nothing that reports one): mains
bool onBattery()
{
	OSDictionary *match = IOService::serviceMatching("IOPMPowerSource");
	if (!match) return false;
	bool seen = false, plugged = false;
	if (OSIterator *it = IOService::getMatchingServices(match)) {
		while (OSObject *o = it->getNextObject()) {
			IOService *s = OSDynamicCast(IOService, o);
			OSObject *v = s ? s->copyProperty("ExternalConnected") : nullptr;
			if (OSBoolean *b = OSDynamicCast(OSBoolean, v)) {
				seen = true;
				plugged = plugged || b->isTrue();
			}
			OSSafeReleaseNULL(v);
		}
		it->release();
	}
	match->release();
	return seen && !plugged;
}

void proofLine(void *ctx, const char *text)
{
	IOLog("anathema-gen9: proof: %s\n", text);
	if (OSString *s = OSString::withCString(text)) {
		static_cast<OSArray *>(ctx)->setObject(s);
		s->release();
	}
}

}

// ---- the service ------------------------------------------------------------------------------------------------------
class AnathemaGen9 : public NVCleanGPU {
	OSDeclareDefaultStructors(AnathemaGen9)
	IOPCIDevice *dev;
	IOMemoryMap *bar;
	Hw hw;
	G9Ops ops;
	uint32_t mode;
	// between the worker thread and IOKit's callers: atomics
	uint32_t stopping, gone, powerWant;	// powerWant: 0 none, 1 off, 2 on
	bool asleep, attached;			// the worker's alone
	// the safe start. Atomics:
	uint32_t offered;			// the window server may open
	uint32_t askedPid;			// one that tried to, not yet seen by the worker
	uint32_t noVk;				// the Metal layer found no Vulkan device
	uint32_t pending;			// OFFER_KEY says "pending"
	uint64_t framesAt;			// the worker's: frames shown when the watch began
	uint32_t downWant, downDone;		// shutting down
	// the worker's alone:
	g9start::Wire wire;
	// the completion interrupt, with anxg9irq=1
	G9 *core;
	IOWorkLoop *irqLoop;
	IOFilterInterruptEventSource *irqSource;
	g9irq::Line line;

	static bool irqFilter(OSObject *owner, IOFilterInterruptEventSource *src);
	static void irqAction(OSObject *owner, IOInterruptEventSource *src, int count);
	bool irqSetup();
	void irqRemove();

	g9start::Host host();
	void answer(const char *what);
	bool ownScreen();
	bool waitForScreen();
	uint64_t frames();
	void offer();
	void takeAway(const char *why);

	static void worker(void *arg);
	void work();
	Brought bringUp();
	void power();
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	                       IOUserClient **handler) override;
	IOReturn setPowerState(unsigned long state, IOService *who) override;
	void systemWillShutdown(IOOptionBits specifier) override;
};

OSDefineMetaClassAndStructors(NVCleanGPU, IOService)
OSDefineMetaClassAndStructors(AnathemaGen9, NVCleanGPU)

// what gpuclient.cpp's newUserClient asks of its GPU: there, and not on its way out
bool NVCleanGPU::begin(UpFn, void *)
{
	up = true;
	return true;
}
void NVCleanGPU::end() { ended = true; }
void NVCleanGPU::free() { IOService::free(); }

static uint32_t taken;		// one chip, one service

IOService *AnathemaGen9::probe(IOService *provider, SInt32 *score)
{
	const uint64_t m = mk_boot_arg("anxgen9", 0);
	if (m < 1 || m > 3) return nullptr;
	IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci || pci->configRead16(kIOPCIConfigVendorID) != 0x8086 || !g9Probe(pci->configRead16(kIOPCIConfigDeviceID))) return nullptr;
	mode = (uint32_t)m;
	return IOService::probe(provider, score);
}

bool AnathemaGen9::start(IOService *provider)
{
	static const IOPMPowerState states[2] = {
		{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
	};
	dev = OSDynamicCast(IOPCIDevice, provider);
	if (!dev || !__sync_bool_compare_and_swap(&taken, 0, 1)) return false;
	if (!IOService::start(provider)) { taken = 0; return false; }
	bar = dev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
	if (!bar || bar->getLength() < g9border::BAR0_SIZE || !accel_g9_init()) {
		mk_log("BAR 0 can't be used: the chip is left alone");
		OSSafeReleaseNULL(bar);
		IOService::stop(provider);
		taken = 0;
		return false;
	}
	PMinit();
	dev->joinPMtree(this);
	registerPowerDriver(this, const_cast<IOPMPowerState *>(states), 2);
	if (mode == 3) {
		pending = 1;
		dev->setProperty(OFFER_KEY, "pending");
	}
	retain();		// the worker's
	if (mk_thread_start(worker, this)) {
		release();
		answer("refused");
		PMstop();
		OSSafeReleaseNULL(bar);
		IOService::stop(provider);
		taken = 0;
		return false;
	}
	mk_log("%s found (anxgen9=%u): %s", g9Probe(dev->configRead16(kIOPCIConfigDeviceID))->name, mode,
	       mode == 3 ? "proofs as soon as the start note is written" : "proofs in 20 s");
	return true;
}

void AnathemaGen9::worker(void *arg)
{
	AnathemaGen9 *me = static_cast<AnathemaGen9 *>(arg);
	me->work();
	__atomic_store_n(&me->gone, 1, __ATOMIC_RELEASE);
	me->release();
}

void AnathemaGen9::power()
{
	const uint32_t want = __atomic_exchange_n(&powerWant, 0, __ATOMIC_ACQ_REL);
	if (!want) return;
	if (want == 1 && !asleep) {
		if (!accel_g9_sleep()) mk_log("the chip did not go to sleep well");
		asleep = true;
		g9start::sleep(&wire.machine);
	} else if (want == 2 && asleep) {
		if (!accel_g9_wake()) mk_log("the chip did not come back: no more work for it");
		asleep = false;
		g9start::wireWake(&wire, mk_now_ns());
	}
	acknowledgeSetPowerState();
}

// ---- the completion interrupt (irq_line.h) ----------------------------------------------------------------------------------
bool AnathemaGen9::irqFilter(OSObject *owner, IOFilterInterruptEventSource *)
{
	g9irq::handle(&static_cast<AnathemaGen9 *>(owner)->line);
	return false;			// all is done here: nothing for the work loop
}
void AnathemaGen9::irqAction(OSObject *, IOInterruptEventSource *, int) {}

// The line's means, and the handler on the device's MSI; never on a pin, which others share. false: polling
bool AnathemaGen9::irqSetup()
{
	line.h = g9irq::Host{
		this,
		[](void *c, uint32_t r) { return opRd(&static_cast<AnathemaGen9 *>(c)->hw, r); },
		[](void *c, uint32_t r, uint32_t v) { opWr(&static_cast<AnathemaGen9 *>(c)->hw, r, v); },
		[](void *c) { return g9Interrupt(static_cast<AnathemaGen9 *>(c)->core); },
		[](void *) { accel_g9_irq_wake(); },
		[](void *) { IODelay(1); },
		[](void *c) { static_cast<AnathemaGen9 *>(c)->irqSource->enable(); },
		[](void *c) { static_cast<AnathemaGen9 *>(c)->irqSource->disable(); },
		[](void *c) { static_cast<AnathemaGen9 *>(c)->irqRemove(); },
		[](void *, g9irq::Why why, uint32_t reg, uint32_t value) {
			if (why == g9irq::ENABLED_ELSEWHERE) mk_log("no completion interrupt, polling: %s (%05x = %08x)", g9irq::whyText(why), reg, value);
			else mk_log("no completion interrupt, polling: %s", g9irq::whyText(why));
		},
	};
	int msi = -1, type = 0;
	for (int i = 0; msi < 0 && dev->getInterruptType(i, &type) == kIOReturnSuccess; i++)
		if (type & kIOInterruptTypePCIMessaged) msi = i;
	if (msi < 0) {
		g9irq::say(&line, g9irq::NO_MSI);
		return false;
	}
	irqLoop = IOWorkLoop::workLoop();
	irqSource = irqLoop ? IOFilterInterruptEventSource::filterInterruptEventSource(this, irqAction, irqFilter, dev, msi) : nullptr;
	if (!irqSource || irqLoop->addEventSource(irqSource) != kIOReturnSuccess) {
		g9irq::say(&line, g9irq::NO_SOURCE);
		OSSafeReleaseNULL(irqSource);
		OSSafeReleaseNULL(irqLoop);
		return false;
	}
	irqSource->disable();		// until the line is switched on
	return true;
}

void AnathemaGen9::irqRemove()
{
	if (irqSource) irqLoop->removeEventSource(irqSource);
	OSSafeReleaseNULL(irqSource);
	OSSafeReleaseNULL(irqLoop);
}

void AnathemaGen9::work()
{
	// with 3 the window server's first start is what counts (SPEC D8); else the system comes up first
	const uint64_t due = mk_now_ns() + (mode == 3 ? 0 : 20000000000ull);
	const g9start::Host h = host();
	bool begun = false;
	uint64_t powerLooked = 0;
	while (!__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
		power();
		if (!begun && !asleep && mk_now_ns() >= due) {
			begun = true;
			clientThreads = true;		// the note's thread runs for ever: the code must stay
			g9start::wireBegin(&wire, h, G9_BUILD_ID, mode);
		}
		// mains or battery, for the core's clock: looked at now and then, told when it changes
		if (!powerLooked || mk_now_ns() - powerLooked >= 2000000000ull) {
			powerLooked = mk_now_ns();
			accel_g9_battery(onBattery());
		}
		const bool busy = accel_g9_pump();
		if (g9irq::storm(&line)) g9irq::say(&line, g9irq::STORM);
		const uint32_t pid = __atomic_exchange_n(&askedPid, 0, __ATOMIC_ACQ_REL);
		const bool none = __atomic_exchange_n(&noVk, 0, __ATOMIC_ACQ_REL);
		if (!asleep && g9start::wireStep(&wire, h, (int)pid, mk_now_ns(), attached && !nvc_accel_ready(), none)) {
			const Brought b = bringUp();
			const bool screen = b == RUNS && mode == 3 && waitForScreen();
			if (b == RUNS && mode == 3 && !screen)
				mk_log("the window server draws on the processor: AnathemaFB doesn't drive this chip's screen (anfb=1), or anametal=0");
			g9start::wireProofs(&wire, h, b != FAILED_PROOFS, b != RUNS ? g9start::USE_NONE : g9start::useFor(mode, screen),
			                    mk_now_ns());
			continue;
		}
		// every way that can't end in an offer any more: AnathemaFB need not wait
		if (begun && (wire.stage == 0 || (wire.stage == 2 && (wire.machine.phase == g9start::OFF ||
		                                                      (g9start::running(&wire.machine) && !wire.machine.desktop)))))
			answer("refused");
		if (__atomic_load_n(&downWant, __ATOMIC_ACQUIRE) && !__atomic_load_n(&downDone, __ATOMIC_ACQUIRE)) {
			accel_g9_line_off();		// the master as it was found
			g9start::wireShutdown(&wire, h);
			__atomic_store_n(&downDone, 1, __ATOMIC_RELEASE);
		}
		// while the note is under way the answer is wanted soon
		accel_g9_idle(busy || wire.stage == 1 || wire.machine.phase == g9start::ARMING);
	}
	answer("refused");
	if (attached && accel_g9_detach() != G9_OK) mk_log("the chip is lost: its memory is kept");
	power();
}

Brought AnathemaGen9::bringUp()
{
	dev->setMemoryEnable(true);
	dev->setBusMasterEnable(true);
	G9Config cfg{};
	cfg.device = dev->configRead16(kIOPCIConfigDeviceID);
	cfg.revision = dev->configRead8(kIOPCIConfigRevisionID);
	const uint16_t ggc = dev->configRead16(g9border::PCI_GGC);
	cfg.entries = ggc == 0xFFFF ? 0 : g9Entries(ggc);
	if (!cfg.entries || g9border::GTT_AT + 8ull * cfg.entries > bar->getLength()) {
		mk_log("graphics control %04x names no global table we can reach", ggc);
		return FAILED_PROOFS;
	}
	hw.bar = reinterpret_cast<volatile uint8_t *>(bar->getVirtualAddress());
	hw.entries = cfg.entries;
	hw.border = 0;			// nothing is written before the border is known
	hw.mapper = IOMapper::copyMapperForDevice(dev);
	ops = G9Ops{&hw, opRd, opWr, opRdPte, opWrPte, opNow, opDelay, opBarrier, opFlush, opAlloc, opFree, opHeap, opUnheap, opLog};

	const size_t bytes = 2 * (size_t)cfg.entries * sizeof(uint64_t);
	uint64_t *work = (uint64_t *)IOMallocData(bytes);
	if (!work) return NO_SERVICE;
	g9border::Found f;
	const g9border::Why why = g9border::choose(cfg.entries, [this](uint32_t e) { return opRdPte(&hw, e); }, work, f);
	IOFreeData(work, bytes);
	if (why != g9border::FOUND) {
		mk_log("no safe place in the global table (%s)", why == g9border::MUTE ? "it reads all ones" : "the firmware uses too much");
		return FAILED_PROOFS;
	}
	hw.border = cfg.border = f.border;
	mk_log("global table: %u entries, %u present, ours from %u", cfg.entries, f.pictures, f.border);

	OSArray *lines = OSArray::withCapacity(64);
	if (!lines) return NO_SERVICE;
	const bool passed = g9proof::run(ops, cfg, {lines, proofLine});
	setProperty("AnathemaGen9Proofs", lines);
	setProperty("AnathemaGen9ProofsPassed", passed ? kOSBooleanTrue : kOSBooleanFalse);
	lines->release();
	mk_log("proofs %s", passed ? "passed" : "failed: no service");
	if (!passed) return FAILED_PROOFS;
	if (mode < 2) return NO_SERVICE;
	// the client hands us the physical addresses of programs' pages, which a translating IOMMU would not let through
	if (hw.mapper) {
		mk_log("the system translates this device's addresses (VT-d): no service");
		return NO_SERVICE;
	}

	// Off unless asked for (SPEC D20). Without a handler the core is not asked to raise anything
	cfg.interrupts = mk_boot_arg("anxg9irq", 0) == 1 && irqSetup();
	int err = 0;
	core = g9Start(&ops, &cfg, &err);
	if (!core) {
		irqRemove();
		mk_log("g9Start: %d: no service", err);
		return FAILED_PROOFS;
	}
	const AccelG9Info info = {
		dev->configRead16(kIOPCIConfigVendorID), cfg.device, dev->configRead16(kIOPCIConfigSubSystemVendorID),
		dev->configRead16(kIOPCIConfigSubSystemID), dev->getBusNumber(), dev->getDeviceNumber(), dev->getFunctionNumber(), cfg.revision,
		mk_memory_size(),
	};
	accel_g9_attach(core, &info);
	attached = true;
	if (cfg.interrupts) {
		const AccelG9Line l = { &line, g9irq::lineOn, g9irq::lineOff, g9irq::lineGone };
		accel_g9_line(&l);
		if (line.on) mk_log("completion interrupt in use (MSI)");
	}
	if (!gpuclient_init()) {
		mk_log("the user client could not be set up: no service");
		return NO_SERVICE;
	}
	begin(nullptr, nullptr);
	setProperty(AGPU_SERVICE_PROPERTY, (unsigned long long)AGPU_ABI_MAJOR, 32);
	registerService();
	mk_log("GPU user client published, for root");
	return RUNS;
}

// ---- the safe start -----------------------------------------------------------------------------------------------------
g9start::Host AnathemaGen9::host()
{
	return g9start::Host{
		this,
		[](void *, int pid) { return isWindowServer(pid); },
		[](void *c) { AnathemaGen9 *me = static_cast<AnathemaGen9 *>(c); me->framesAt = me->frames(); },
		// AnathemaFB counts each frame the display pipe copied to the screen: only that is a picture
		[](void *c) -> uint32_t { AnathemaGen9 *me = static_cast<AnathemaGen9 *>(c); return me->frames() > me->framesAt; },
		[](void *c) { static_cast<AnathemaGen9 *>(c)->offer(); },
		[](void *c, const char *why) { static_cast<AnathemaGen9 *>(c)->takeAway(why); },
		[](void *, int pid) { proc_signal(pid, SIGKILL); },
	};
}

// the pending answer, once; "refused" also after an offer is taken back
void AnathemaGen9::answer(const char *what)
{
	if (__atomic_exchange_n(&pending, 0, __ATOMIC_ACQ_REL)) dev->setProperty(OFFER_KEY, what);
}

// SPEC D15: AnathemaFB has started on this device (its start publishes "AnathemaFBModes")
bool AnathemaGen9::ownScreen()
{
	bool found = false;
	if (OSIterator *it = dev->getChildIterator(gIOServicePlane)) {
		while (OSObject *o = it->getNextObject())
			if (IOService *s = OSDynamicCast(IOService, o))
				found = found || (s->metaCast("AnathemaFB") && s->getProperty("AnathemaFBModes"));
		it->release();
	}
	return found;
}

// on the worker, before the offer; bounded
bool AnathemaGen9::waitForScreen()
{
	uint32_t metal = 0;
	if (PE_parse_boot_argn("anametal", &metal, sizeof(metal)) && !metal) return false;
	for (int i = 0; i < 50 && !ownScreen(); i++) IOSleep(100);
	return ownScreen();
}

uint64_t AnathemaGen9::frames()
{
	OSObject *o = dev->copyProperty("AnathemaFramesShown");
	OSNumber *n = OSDynamicCast(OSNumber, o);
	const uint64_t v = n ? n->unsigned64BitValue() : 0;
	OSSafeReleaseNULL(o);
	return v;
}

// the registry is how the desktop learns of the chip: AnathemaAccel's personality for it waits for the mark on the PCI device
void AnathemaGen9::offer()
{
	setProperty("AnathemaGPU3D", true);
	// what AnathemaGA reports as video memory: a quarter of the machine's, as much as one program may take
	dev->setProperty("AnathemaVRAMBytes", mk_memory_size() / 4, 64);
	dev->setProperty("AnathemaGen9Desktop", true);
	__atomic_store_n(&offered, 1, __ATOMIC_RELEASE);
	dev->registerService();
	answer("offered");		// after registerService: an open that waited now finds matching under way
	// for a real PC: was this before the window server started?
	mk_log("the window server may use the chip, %llu ms after the boot", (unsigned long long)(mk_now_ns() / 1000000));
}

// Refused from now on, and the accelerator on this device no longer names the Metal layer or offers display pipes, so that
// the next window server draws on the processor (metalTurnedOff in AnathemaGA.cpp reads the same mark)
void AnathemaGen9::takeAway(const char *why)
{
	__atomic_store_n(&offered, 0, __ATOMIC_RELEASE);
	dev->setProperty("AnathemaMetalOff", true);
	dev->setProperty(OFFER_KEY, "refused");
	dev->setProperty("AnathemaMetal", false);
	dev->removeProperty("AnathemaGen9Desktop");
	removeProperty("AnathemaGPU3D");
	if (OSIterator *it = dev->getChildIterator(gIOServicePlane)) {
		while (OSObject *o = it->getNextObject()) {
			IOService *s = OSDynamicCast(IOService, o);
			if (!s || !s->metaCast("AnathemaGA")) continue;
			s->removeProperty("MetalPluginName");
			s->removeProperty("MetalPluginClassName");
			s->removeProperty("IOAccelDisplayPipeCapabilities");
		}
		it->release();
	}
	mk_log("chip taken from the window server: %s", why);
}

void AnathemaGen9::systemWillShutdown(IOOptionBits specifier)
{
	if (!__atomic_load_n(&gone, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&downWant, 1, __ATOMIC_RELEASE);
		accel_g9_kick();
		for (int i = 0; i < 300 && !__atomic_load_n(&downDone, __ATOMIC_ACQUIRE); i++) IOSleep(10);
	}
	IOService::systemWillShutdown(specifier);
}

// Root's programs, and with anxgen9=3 the window server while the safe start allows it; nobody else (SPEC D3). The shared client
// would also let others in
IOReturn AnathemaGen9::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                     IOUserClient **handler)
{
	const uid_t uid = kauth_cred_getuid(kauth_cred_get());
	if (type == NO_VULKAN_TYPE) {
		// the window server alone speaks for the desktop (SPEC D15)
		if (uid != WINDOWSERVER_UID || !isWindowServer(proc_selfpid())) return kIOReturnNotPrivileged;
		// kIOReturnOffline to one caller only: the window server restarts itself on it, and must not do so again and again
		uint32_t was = 1;
		if (!__atomic_compare_exchange_n(&offered, &was, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return kIOReturnNotReady;
		// before the answer: the window server that comes next must find the chip gone. The note follows on the worker
		takeAway(g9start::whyText(g9start::NO_VULKAN));
		__atomic_store_n(&noVk, 1, __ATOMIC_RELEASE);
		accel_g9_kick();
		return kIOReturnOffline;
	}
	if (uid != 0) {
		const int pid = proc_selfpid();
		if (mode != 3 || uid != WINDOWSERVER_UID || !isWindowServer(pid)) return kIOReturnNotPrivileged;
		// told also when refused: one that opened its display pipes before the chip was taken away is restarted
		__atomic_store_n(&askedPid, (uint32_t)pid, __ATOMIC_RELEASE);
		accel_g9_kick();
		if (!__atomic_load_n(&offered, __ATOMIC_ACQUIRE) || !ownScreen()) return kIOReturnNotPrivileged;
	}
	return NVCleanGPU::newUserClient(owningTask, securityID, type, properties, handler);
}

IOReturn AnathemaGen9::setPowerState(unsigned long state, IOService *)
{
	if (__atomic_load_n(&gone, __ATOMIC_ACQUIRE)) return kIOPMAckImplied;
	__atomic_store_n(&powerWant, state ? 2u : 1u, __ATOMIC_RELEASE);
	accel_g9_kick();
	return 60 * 1000 * 1000;	// the longest: the proofs may be running; the worker acknowledges
}

// no new connections; the worker ends the core (which ends all work); only then does the BAR go
void AnathemaGen9::stop(IOService *provider)
{
	end();
	__atomic_store_n(&stopping, 1, __ATOMIC_RELEASE);
	accel_g9_kick();
	while (!__atomic_load_n(&gone, __ATOMIC_ACQUIRE)) IOSleep(10);
	PMstop();
	OSSafeReleaseNULL(hw.mapper);
	OSSafeReleaseNULL(bar);
	IOService::stop(provider);
}

void AnathemaGen9::free()
{
	OSSafeReleaseNULL(bar);
	NVCleanGPU::free();
}
