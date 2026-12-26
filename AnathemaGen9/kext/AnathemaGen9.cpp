// AnathemaGen9: the IOKit service around the Gen9 core and the shared GPU user client.
//
// Off unless the boot argument anxgen9 is 1 or 2 (SPEC D3): else probe says no before it looks at the device. 20 s after the start a
// worker thread runs the proofs (g9_proof.h) once; their lines go to the log and the registry (AnathemaGen9Proofs). With anxgen9=2 and
// all of them passed it then starts the core for good and publishes the user client, for root's programs alone. The same thread is
// the core's pump (SPEC D5) and does sleep and wake, so that no power callback waits for the chip.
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
#include "kext.h"
#include "scantwin.h"
#include "accel_g9.h"
#include "g9_border.h"
#include "g9_proof.h"
#include "g9_regs.h"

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

	static void worker(void *arg);
	void work();
	void bringUp();
	void power();
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	                       IOUserClient **handler) override;
	IOReturn setPowerState(unsigned long state, IOService *who) override;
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
	if (m != 1 && m != 2) return nullptr;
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
	dev->setMemoryEnable(true);
	dev->setBusMasterEnable(true);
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
	retain();		// the worker's
	if (mk_thread_start(worker, this)) {
		release();
		PMstop();
		OSSafeReleaseNULL(bar);
		IOService::stop(provider);
		taken = 0;
		return false;
	}
	mk_log("%s found (anxgen9=%u): proofs in 20 s", g9Probe(dev->configRead16(kIOPCIConfigDeviceID))->name, mode);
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
	} else if (want == 2 && asleep) {
		if (!accel_g9_wake()) mk_log("the chip did not come back: no more work for it");
		asleep = false;
	}
	acknowledgeSetPowerState();
}

void AnathemaGen9::work()
{
	const uint64_t due = mk_now_ns() + 20000000000ull;
	bool tried = false;
	while (!__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
		power();
		if (!tried && !asleep && mk_now_ns() >= due) {
			tried = true;
			bringUp();
			continue;
		}
		accel_g9_idle(accel_g9_pump());
	}
	if (attached && accel_g9_detach() != G9_OK) mk_log("the chip is lost: its memory is kept");
	power();
}

void AnathemaGen9::bringUp()
{
	G9Config cfg{};
	cfg.device = dev->configRead16(kIOPCIConfigDeviceID);
	cfg.revision = dev->configRead8(kIOPCIConfigRevisionID);
	const uint16_t ggc = dev->configRead16(g9border::PCI_GGC);
	cfg.entries = ggc == 0xFFFF ? 0 : g9Entries(ggc);
	if (!cfg.entries || g9border::GTT_AT + 8ull * cfg.entries > bar->getLength()) {
		mk_log("graphics control %04x names no global table we can reach", ggc);
		return;
	}
	hw.bar = reinterpret_cast<volatile uint8_t *>(bar->getVirtualAddress());
	hw.entries = cfg.entries;
	hw.border = 0;			// nothing is written before the border is known
	hw.mapper = IOMapper::copyMapperForDevice(dev);
	ops = G9Ops{&hw, opRd, opWr, opRdPte, opWrPte, opNow, opDelay, opBarrier, opFlush, opAlloc, opFree, opHeap, opUnheap, opLog};

	const size_t bytes = 2 * (size_t)cfg.entries * sizeof(uint64_t);
	uint64_t *work = (uint64_t *)IOMallocData(bytes);
	if (!work) return;
	g9border::Found f;
	const g9border::Why why = g9border::choose(cfg.entries, [this](uint32_t e) { return opRdPte(&hw, e); }, work, f);
	IOFreeData(work, bytes);
	if (why != g9border::FOUND) {
		mk_log("no safe place in the global table (%s)", why == g9border::MUTE ? "it reads all ones" : "the firmware uses too much");
		return;
	}
	hw.border = cfg.border = f.border;
	mk_log("global table: %u entries, %u present, ours from %u", cfg.entries, f.pictures, f.border);

	OSArray *lines = OSArray::withCapacity(64);
	if (!lines) return;
	const bool passed = g9proof::run(ops, cfg, {lines, proofLine});
	setProperty("AnathemaGen9Proofs", lines);
	setProperty("AnathemaGen9ProofsPassed", passed ? kOSBooleanTrue : kOSBooleanFalse);
	lines->release();
	mk_log("proofs %s", passed ? "passed" : "failed: no service");
	if (!passed || mode != 2) return;
	// the client hands us the physical addresses of programs' pages, which a translating IOMMU would not let through
	if (hw.mapper) {
		mk_log("the system translates this device's addresses (VT-d): no service");
		return;
	}

	int err = 0;
	G9 *core = g9Start(&ops, &cfg, &err);
	if (!core) {
		mk_log("g9Start: %d: no service", err);
		return;
	}
	const AccelG9Info info = {
		dev->configRead16(kIOPCIConfigVendorID), cfg.device, dev->configRead16(kIOPCIConfigSubSystemVendorID),
		dev->configRead16(kIOPCIConfigSubSystemID), dev->getBusNumber(), dev->getDeviceNumber(), dev->getFunctionNumber(), cfg.revision,
		mk_memory_size(),
	};
	accel_g9_attach(core, &info);
	attached = true;
	clientThreads = true;
	if (!gpuclient_init()) {
		mk_log("the user client could not be set up: no service");
		return;
	}
	begin(nullptr, nullptr);
	setProperty(AGPU_SERVICE_PROPERTY, (unsigned long long)AGPU_ABI_MAJOR, 32);
	registerService();
	mk_log("GPU user client published, for root");
}

// anxgen9=2 is for root's programs alone at first (SPEC D3); the shared client would also let others in
IOReturn AnathemaGen9::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                     IOUserClient **handler)
{
	if (kauth_cred_getuid(kauth_cred_get()) != 0) return kIOReturnNotPrivileged;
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
