// The shared GPU user client (gpuclient.cpp, gpusync.cpp, gpulimit.cpp, surffence.cpp of NVClean, as they are but for the one line that
// run_accel.sh adds) on accel_g9, the core and the simulated chip, with threads and the client's own threads. What IOKit would pass
// in and out is built by hand, as tools/clientcheck does it.
// SPDX-License-Identifier: MIT
#include "host.h"
#include <random>
#define private public		// to say that the GPU is up
#include "kext.h"
#undef private
#include "gpuclient_patched.cpp"
#ifdef G9_WISHES		// the two patches: our driver's number, and a wait that says the device is lost
#define LOST_WAIT kIOReturnNoDevice
#define DRIVER ANX_DRIVER_GEN9
#else
#define LOST_WAIT kIOReturnSuccess
#define DRIVER AGPU_DRIVER_NVCLEAN
#endif

using namespace host;
using g9sim::Cmds;

uid_t test_uid;
bool test_console = true;
int test_tasks;
IOReturn IOUserClient::clientHasPrivilege(task_t, const char *) { return test_console ? kIOReturnSuccess : kIOReturnNotPrivileged; }
NVCleanGPU *NVCleanGPU::create(IOPCIDevice *, const nvc_gpu_desc *) { return nullptr; }
void NVCleanGPU::free() {}
IOReturn scan_twin(const void *, uint32_t, uint32_t, nvc_accel_conn *, uint64_t, uint64_t, uint32_t, uint64_t *state)
{
	*state = 0;
	return kIOReturnUnsupported;
}
void scan_twin_gone(const void *) {}

namespace {

NVCleanGPU gpu;
constexpr uint64_t BATCH = 0x100000, DATA = 0x200000, PAGE = 4096;
std::atomic<uintptr_t> nextTask{16};

struct Buffer {
	uint32_t handle = 0;
	uint64_t mapHandle = 0, size = 0;
	IOMemoryDescriptor *md = nullptr;		// the program's mapping: it keeps the pages
	uint32_t *cpu() { return (uint32_t *)md->bytes; }
};

struct Program {
	Machine &m;
	task_t task;
	IOUserClient *uc = nullptr;
	explicit Program(Machine &machine, task_t t = nullptr) : m(machine), task(t ? t : (task_t)nextTask++) { open(); }
	bool open() { return gpu.newUserClient(task, nullptr, AGPU_CLIENT_TYPE, nullptr, &uc) == kIOReturnSuccess; }
	IOReturn call(uint32_t sel, const uint64_t *in = nullptr, uint32_t nin = 0, const void *sin = nullptr, size_t sil = 0,
	              uint64_t *out = nullptr, uint32_t nout = 0, void *sout = nullptr, size_t sol = 0)
	{
		IOExternalMethodArguments a = {};
		std::vector<uint8_t> inl;		// IOKit copies what fits a message
		a.scalarInput = in;
		a.scalarInputCount = nin;
		a.scalarOutput = out;
		a.scalarOutputCount = nout;
		a.structureOutput = sout;
		a.structureOutputSize = (uint32_t)sol;
		if (sil > 4096)
			a.structureInputDescriptor = IOMemoryDescriptor::forUser(sin, sil);
		else if (sil) {
			inl.assign((const uint8_t *)sin, (const uint8_t *)sin + sil);
			a.structureInput = inl.data();
			a.structureInputSize = (uint32_t)sil;
		}
		const IOReturn rc = uc->externalMethod(sel, &a, nullptr, nullptr, nullptr);
		if (a.structureInputDescriptor) a.structureInputDescriptor->release();
		return rc;
	}
	IOReturn one(uint32_t sel, uint64_t in) { return call(sel, &in, 1); }
	template <typename T> IOReturn in(uint32_t sel, const T &s) { return call(sel, nullptr, 0, &s, sizeof(s)); }
	uint64_t param(uint64_t p)
	{
		uint64_t v = ~0ull;
		return call(AGPU_GETPARAM, &p, 1, nullptr, 0, &v, 1) ? ~0ull : v;
	}
	IOReturn vmInit()
	{
		const agpu_vm_init a = { 1ull << 40, 1ull << 30 };
		return in(AGPU_VM_INIT, a);
	}
	IOReturn boNew(uint64_t size, Buffer *b, uint32_t domain = AGPU_BO_DOMAIN_GART | AGPU_BO_DOMAIN_MAPPABLE, uint32_t flags = 0)
	{
		agpu_bo_new n = {}, o = {};
		n.info.domain = domain;
		n.info.size = size;
		n.info.tile_flags = flags;
		const IOReturn rc = call(AGPU_BO_NEW, nullptr, 0, &n, sizeof n, nullptr, 0, &o, sizeof o);
		if (rc) return rc;
		b->handle = o.info.handle;
		b->mapHandle = o.info.map_handle;
		b->size = o.info.size;
		return rc;
	}
	IOReturn map(Buffer &b)
	{
		IOOptionBits o = 0;
		return uc->clientMemoryForType((UInt32)b.mapHandle, &o, &b.md);
	}
	void unmap(Buffer &b)
	{
		if (b.md) b.md->release();
		b.md = nullptr;
	}
	IOReturn bind(uint32_t op, uint32_t handle, uint64_t addr, uint64_t range, uint64_t off = 0, uint32_t flags = 0)
	{
		const agpu_vm_bind_op o = { op, flags, handle, 0, addr, off, range };
		const agpu_vm_bind b = { 1, 0, 0, 0, 0, 0, (uint64_t)&o };
		return in(AGPU_VM_BIND, b);
	}
	IOReturn chanAlloc(int *ch, uint32_t runlist = AGPU_ENGINE_RUNLIST_GR, uint32_t nr = 0)
	{
		agpu_channel_alloc a = {}, o = {};
		a.tt_ctxdma_handle = runlist;
		a.nr_subchan = nr;
		const IOReturn rc = call(AGPU_CHANNEL_ALLOC, nullptr, 0, &a, sizeof a, nullptr, 0, &o, sizeof o);
		if (!rc) *ch = o.channel;
		return rc;
	}
	uint32_t sync()
	{
		uint64_t initial = 0, h = 0;
		CHECK(!call(AGPU_SYNC_CREATE, &initial, 1, nullptr, 0, &h, 1));
		return (uint32_t)h;
	}
	IOReturn exec(int ch, const std::vector<agpu_exec_push> &p, uint32_t sig = 0, uint64_t point = 0)
	{
		const agpu_sync s = { AGPU_SYNC_TIMELINE, sig, point };
		const agpu_exec e = { (uint32_t)ch, (uint32_t)p.size(), 0, sig ? 1u : 0, 0, (uint64_t)&s, (uint64_t)p.data() };
		return in(AGPU_EXEC, e);
	}
	IOReturn wait(uint32_t h, uint64_t point, uint64_t ns = 5000000000ull)
	{
		struct { agpu_sync_wait w; agpu_sync_point p; } a = { { ns, 0, 1 }, { h, 0, point } };
		uint64_t first = 0;
		return call(AGPU_SYNC_WAIT, nullptr, 0, &a, sizeof a, &first, 1);
	}
	void close()
	{
		if (!uc) return;
		uc->clientClose();
		uc->release();
		uc = nullptr;
	}
	~Program() { close(); }
};

// a program ready to draw: batches and data mapped at both ends, one channel, one timeline
struct Drawer : Program {
	Buffer batch, data;
	int ch = 0;
	uint32_t syncH = 0, slot = 0;
	uint64_t point = 0;
	bool ready = false;
	Drawer(Machine &machine, task_t t = nullptr) : Program(machine, t)
	{
		if (!uc) return;
		ready = !vmInit() && !boNew(4 * PAGE, &batch) && !boNew(PAGE, &data) && !map(batch) && !map(data) &&
		        !bind(AGPU_VM_BIND_OP_MAP, batch.handle, BATCH, 4 * PAGE) && !bind(AGPU_VM_BIND_OP_MAP, data.handle, DATA, PAGE) &&
		        !chanAlloc(&ch);
		if (!ready) return;
		syncH = sync();
		for (uint32_t i = 0; i < PAGE / 4; i++) m.poke(data.cpu() + i, 0);
	}
	agpu_exec_push put(const Cmds &k)
	{
		const uint32_t n = slot++ % 128;
		for (size_t i = 0; i < k.d.size(); i++) m.poke(batch.cpu() + n * 32 + i, k.d[i]);
		return { BATCH + n * 128, (uint32_t)k.d.size() * 4, 0 };
	}
	agpu_exec_push store(uint32_t at, uint32_t v) { Cmds k; k.store(DATA + 4 * at, v).end(); return put(k); }
	agpu_exec_push gate(uint32_t at) { Cmds k; k.waitFor(DATA + 4 * at, 1).end(); return put(k); }
	agpu_exec_push endless() { Cmds k; k.start(BATCH + (slot % 128) * 128).noop(); return put(k); }
	IOReturn draw(const std::vector<agpu_exec_push> &p)
	{
		const IOReturn rc = exec(ch, p, syncH, point + 1);
		if (!rc) point++;
		return rc;
	}
	IOReturn finish(uint64_t ns = 5000000000ull) { return wait(syncH, point, ns); }
	uint32_t at(uint32_t i) { return m.peek(data.cpu() + i); }
	~Drawer()
	{
		unmap(batch);
		unmap(data);
	}
};

uint64_t used(GLimit what) { return glimit_used(what); }
// the client's reaper frees what a program still had mapped, and teardowns give the rest back
bool settled(long buffersWanted = 0)
{
	for (int i = 0; i < 5000; i++) {
		if (buffers == buffersWanted && (buffersWanted || (!used(GL_SYSTEM) && !used(GL_VIDEO) && !used(GL_CHANNELS) && !used(GL_CLIENTS))))
			return true;
		usleep(1000);
	}
	printf("  left: %ld buffers, system %llu, video %llu, channels %llu, clients %llu\n", buffers.load(), (unsigned long long)used(GL_SYSTEM),
	       (unsigned long long)used(GL_VIDEO), (unsigned long long)used(GL_CHANNELS), (unsigned long long)used(GL_CLIENTS));
	return false;
}

// ---- the tests ----
void refusals(Machine &m)
{
	Drawer p(m);
	CHECK(p.ready);
	CHECK(p.param(AGPU_PARAM_ABI_VERSION) == AGPU_ABI_VERSION && p.param(AGPU_PARAM_PCI_DEVICE) == 0x1912);
	CHECK(p.param(AGPU_PARAM_EXEC_PUSH_MAX) == 512 && p.param(AGPU_PARAM_VRAM_BAR_SIZE) == 0);
	const uint64_t f = p.param(AGPU_PARAM_FEATURES);
	CHECK((f & AGPU_FEATURE_EXEC) && !(f & (AGPU_FEATURE_SPARSE | AGPU_FEATURE_VRAM_MAP | AGPU_FEATURE_BO_EXPORT)));
	agpu_device_info di;
	CHECK(!p.call(AGPU_DEVICE_INFO, nullptr, 0, nullptr, 0, nullptr, 0, &di, sizeof di) && di.vendor_id == 0x8086);
	Buffer b;
	CHECK(p.boNew(PAGE, &b, AGPU_BO_DOMAIN_VRAM) == kIOReturnNoResources);		// no video memory
	CHECK(p.boNew(PAGE, &b, AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_MAPPABLE) == kIOReturnUnsupported);
	CHECK(!p.boNew(PAGE, &b, AGPU_BO_DOMAIN_VRAM | AGPU_BO_DOMAIN_GART) && b.mapHandle);	// falls back to system memory
	CHECK(p.bind(AGPU_VM_BIND_OP_MAP, 0, 0x800000, PAGE, 0, AGPU_VM_BIND_SPARSE) == kIOReturnUnsupported);
	CHECK(p.bind(AGPU_VM_BIND_OP_MAP, b.handle, 0x800000, PAGE, 0, 6) == kIOReturnUnsupported);		// a kind
	CHECK(!p.one(AGPU_BO_CLOSE, b.handle));
	int ch;
	CHECK(p.chanAlloc(&ch, AGPU_ENGINE_RUNLIST_CE) == kIOReturnUnsupported);
	CHECK(p.chanAlloc(&ch, AGPU_ENGINE_RUNLIST_GR, 1) == kIOReturnUnsupported);
	CHECK(p.exec(p.ch, { { BATCH + 4, 8, 0 } }) == kIOReturnBadArgument);
	agpu_exec_push odd = p.store(5, 55);
	odd.va_len -= 4;		// a multiple of 4 is enough
	CHECK(!p.draw({ odd }) && !p.finish() && p.at(5) == 55);
	CHECK(p.param(AGPU_PARAM_DRIVER) == DRIVER);
	CHECK(p.param(ANX_PARAM_SLICE_MASK) == 1 && p.param(ANX_PARAM_SUBSLICE_MASK) == 7 && p.param(ANX_PARAM_EUS) == 24);
	CHECK(p.param(ANX_PARAM_TIMESTAMP_HZ) > 1000000 && p.param(ANX_PARAM_TIMESTAMP) != 0 && p.param(ANX_PARAM_DEVICE_LOST) == 0);
	test_uid = 501;
	test_console = false;
	Program q(m);
	CHECK(!q.uc);
	test_uid = 0;
	test_console = true;
}

void two_programs(Machine &m)
{
	auto work = [&m](uint32_t who) {
		Drawer p(m);
		CHECK(p.ready);
		if (!p.ready) return;
		for (uint32_t round = 1; round <= 20; round++) {
			Buffer b;
			const uint64_t va = 0x400000;
			CHECK(!p.boNew(3 * PAGE, &b) && !p.map(b) && !p.bind(AGPU_VM_BIND_OP_MAP, b.handle, va, 3 * PAGE));
			Cmds k;
			k.store(va + 2 * PAGE, who * 1000 + round).end();
			CHECK(!p.draw({ p.put(k), p.store(1, round) }) && !p.finish());
			CHECK(m.peek(b.cpu() + 2 * PAGE / 4) == who * 1000 + round && p.at(1) == round);
			// the middle of a binding goes: the client maps both ends again
			CHECK(!p.bind(AGPU_VM_BIND_OP_UNMAP, 0, va + PAGE, PAGE));
			Cmds l;
			l.store(va, round).end();
			CHECK(!p.draw({ p.put(l) }) && !p.finish() && m.peek(b.cpu()) == round);
			CHECK(!p.bind(AGPU_VM_BIND_OP_UNMAP, 0, va, 3 * PAGE));
			p.unmap(b);
			CHECK(!p.one(AGPU_BO_CLOSE, b.handle));
		}
	};
	std::thread a(work, 1), b(work, 2);
	a.join();
	b.join();
}

void many_entries(Machine &m)
{
	Drawer p(m);
	std::vector<agpu_exec_push> v;
	for (uint32_t i = 0; i < 512; i++) v.push_back(p.store(i, i + 1));
	const uint64_t before = m.count("client-batch");
	CHECK(!p.draw(v) && !p.draw(v) && !p.draw(v) && !p.draw({}) && !p.finish());
	CHECK(m.count("client-batch") - before == 3 * 512 && p.at(511) == 512);
}

// a hang: the guilty program hears of it and the other goes on
void hangs(Machine &m)
{
	g9SetLimit(m.core, 100000000);
	Drawer a(m), b(m);
	CHECK(!a.draw({ a.endless() }) && !a.draw({ a.store(1, 2) }) && !b.draw({ b.store(1, 7) }));
	CHECK(a.finish() == LOST_WAIT);		// the wait ends, and does not pass for success (CLIENT-WISHES 3)
	CHECK(a.param(ANX_PARAM_DEVICE_LOST) == 1 && b.param(ANX_PARAM_DEVICE_LOST) == 0);
	CHECK(a.at(1) == 0);
	CHECK(a.exec(a.ch, { a.store(1, 3) }) == kIOReturnNoDevice);
	CHECK(!b.finish() && b.at(1) == 7 && !b.draw({ b.store(2, 8) }) && !b.finish() && b.at(2) == 8);
	CHECK(!a.bind(AGPU_VM_BIND_OP_UNMAP, 0, DATA, PAGE));
	g9SetLimit(m.core, 100000000000ull);
}

// programs killed in every kind of wait
void killed_programs(Machine &m)
{
	Drawer other(m);
	for (int where = 0; where < 3; where++) {
		Drawer p(m);
		CHECK(!p.draw({ p.gate(0) }));
		std::vector<agpu_exec_push> v(512, p.store(1, 5));
		CHECK(!p.draw(v));
		std::atomic<bool> kill{false};
		std::atomic<IOReturn> rc{1};
		std::thread t([&] {
			killed = &kill;
			if (where == 0) rc = p.wait(p.syncH, p.point, UINT64_MAX);		// SYNC_WAIT
			if (where == 1) { p.draw(v); rc = p.draw(v); }				// EXEC, waiting for room
			if (where == 2) rc = p.bind(AGPU_VM_BIND_OP_UNMAP, 0, DATA, PAGE);	// VM_BIND, waiting for the jobs
		});
		usleep(20000);
		CHECK(rc == 1);
		kill = true;
		gsync_kick();
		accel_g9_limits(0, 0, 50000000);
		t.join();
		if (where == 0) CHECK(rc == kIOReturnAborted);
		if (where == 1) CHECK(rc == kIOReturnBusy);
		accel_g9_limits(0, 0, 2000000000ull);
		p.close();		// IOKit closes what the dead program had
		CHECK(!other.draw({ other.store(0, where + 1) }) && !other.finish() && other.at(0) == uint32_t(where + 1));
	}
}

// a channel freed while a thread waits for its work, which will never finish: the wait ends, and says so
void freed_channel(Machine &m)
{
#ifdef G9_WISHES		// the unchanged client drops the point without a signal
	Drawer p(m);
	CHECK(!p.draw({ p.gate(0) }));
	std::atomic<IOReturn> rc{1};
	std::thread t([&] { rc = p.wait(p.syncH, p.point, UINT64_MAX); });
	usleep(10000);
	CHECK(rc == 1);
	CHECK(!p.one(AGPU_CHANNEL_FREE, p.ch));
	t.join();
	CHECK(rc == kIOReturnNoDevice && p.param(ANX_PARAM_DEVICE_LOST) == 1);
#endif
}

// close with everything in use and work that would never end
void close_under_load(Machine &m)
{
	Drawer other(m);
	{
		Drawer p(m), q(m, p.task);		// two connections of one program
		int more = 0;
		CHECK(!p.chanAlloc(&more));
		CHECK(!p.draw({ p.endless() }) && !p.exec(more, { p.store(0, 1) }) && !q.draw({ q.store(0, 1) }));
		CHECK(q.finish(20000000) == kIOReturnTimeout);		// no preemption: it waits behind the endless one
		const uint64_t t0 = mk_now_ns();
		p.close();
		CHECK(mk_now_ns() - t0 < 20000000000ull);
		CHECK(!q.finish() && q.at(0) == 1);
	}
	CHECK(!other.draw({ other.store(0, 4) }) && !other.finish() && other.at(0) == 4);
	// a close while another thread of the program is in a call
	for (int i = 0; i < 4; i++) {
		Drawer p(m);
		CHECK(!p.draw({ p.gate(0) }));
		p.uc->retain();		// the port's reference, held across the call
		std::thread t([&] { p.wait(p.syncH, p.point, UINT64_MAX); });
		usleep(2000 * i);
		p.uc->clientClose();
		t.join();
		p.uc->release();
	}
}

// random selectors and arguments, the same every run
void hostile(Machine &m)
{
	g9SetLimit(m.core, 20000000);
	std::mt19937_64 r(0x6a09e667);
	std::vector<uint8_t> pool(4096 * sizeof(agpu_vm_bind_op));
	Drawer good(m);
	auto pick = [&](std::initializer_list<uint64_t> l) { return l.begin()[r() % l.size()]; };
	auto value = [&]() -> uint64_t {
		return pick({ 0, 1, 2, 3, 4, 5, r() % 8, r() % 64, PAGE, 2 * PAGE, BATCH, DATA, DATA + PAGE, 0x400000, 1ull << 22, 1ull << 30,
		              1ull << 40, 1ull << 47, 1ull << 48, ~0ull, ~4095ull, r(), (r() % 1024) * PAGE, 0x108, 512, 513, 4096, 4097 });
	};
	auto pointer = [&]() -> uint64_t { return r() % 8 ? (uint64_t)pool.data() : pick({ 0, 8, 4095 }); };
	// what the pointers point to
	auto scramble = [&](uint32_t kind, uint32_t n) {
		for (uint32_t i = 0; i < n; i++) {
			if (kind == 0) ((agpu_exec_push *)pool.data())[i] = { BATCH + (r() % 2048) * 8, uint32_t(8 * (1 + r() % 8)), uint32_t(r() % 9 ? 0 : r()) };
			if (kind == 1) ((agpu_vm_bind_op *)pool.data())[i] = { uint32_t(r() % 3), uint32_t(r() % 8 ? 0 : pick({ 1, AGPU_VM_BIND_SPARSE })),
				uint32_t(r() % 12), 0, r() % 4 ? (r() % 64) * PAGE + 0x400000 : value(), r() % 4 ? (r() % 4) * PAGE : value(),
				r() % 4 ? (1 + r() % 8) * PAGE : value() };
			if (kind == 2) ((agpu_sync *)pool.data())[i] = { uint32_t(r() % 3), uint32_t(r() % 8), r() % 16 };
		}
	};
	Drawer *h = nullptr;
	uint32_t results = 0;
	for (int i = 0; i < 6000; i++) {
		if (!h || i % 200 == 0) {
			delete h;
			h = new Drawer(m, (task_t)7777);
			CHECK(h->ready);
		}
		uint64_t in[3] = { value(), value(), value() }, out[3] = {};
		uint32_t nin = r() % 3, nout = r() % 3, sel = uint32_t(r() % 0x90);
		if (r() % 3 == 0) sel = (uint32_t)pick({ AGPU_VM_BIND, AGPU_EXEC, AGPU_BO_NEW, AGPU_BO_CLOSE, AGPU_CHANNEL_ALLOC, AGPU_CHANNEL_FREE });
		uint8_t s[8192], o[4096];
		for (size_t k = 0; k < sizeof s; k += 8) { const uint64_t v = value(); memcpy(s + k, &v, 8); }
		size_t sil = pick({ 0, 4, 8, 16, 24, 32, 40, 48, 64, 80, r() % 300, 4104, 8192 }), sol = pick({ 0, 4, 8, 16, 40, 48, 64, 96, 128, 4096 });
		switch (sel) {
		case AGPU_EXEC: {
			const uint32_t n = uint32_t(r() % 3 ? r() % 4 : r() % 600);
			scramble(0, n < 600 ? n : 600);
			// no waits: a program may wait for ever on what it never signals
			const agpu_exec e = { uint32_t(r() % 3), n, 0, 0, 0, 0, pointer() };
			memcpy(s, &e, sizeof e);
			sil = sizeof e;
			break;
		}
		case AGPU_VM_BIND: {
			const uint32_t n = uint32_t(r() % 3 ? r() % 4 : r() % 300);
			scramble(1, n);
			const agpu_vm_bind b = { r() % 16 ? n : 5000, uint32_t(r() % 3), 0, 0, 0, 0, pointer() };
			memcpy(s, &b, sizeof b);
			sil = sizeof b;
			break;
		}
		case AGPU_SYNC_WAIT: {
			agpu_sync_wait *w = (agpu_sync_wait *)s;
			w->timeout_ns = r() % 100000;
			w->flags = uint32_t(r() % 4);
			w->count = uint32_t(r() % 3 ? r() % 4 : 256);
			sil = sizeof *w + (r() % 8 ? w->count : r() % 300) * sizeof(agpu_sync_point);
			if (sil > sizeof s) sil = sizeof s;
			for (uint32_t k = 0; k < w->count && 16 + (k + 1) * 16 <= sil; k++) ((agpu_sync_point *)(w + 1))[k] = { uint32_t(r() % 8), 0, r() % 16 };
			break;
		}
		case AGPU_BO_NEW:
			if (r() % 2) {
				agpu_bo_new n = {};
				n.info.domain = uint32_t(r() % 32);
				n.info.size = pick({ 0, 1, PAGE, 65536, 1ull << 20, 1ull << 40, ~0ull });
				n.info.tile_flags = r() % 4 ? 0 : uint32_t(r());
				n.align = r() % 4 ? 0 : uint32_t(r());
				memcpy(s, &n, sizeof n);
				sil = sol = sizeof n;
			}
			break;
		case AGPU_CHANNEL_ALLOC:
			if (r() % 2) {
				agpu_channel_alloc a = {};
				a.tt_ctxdma_handle = uint32_t(pick({ 1, 0x30, 0x300, 0 }));
				a.nr_subchan = uint32_t(r() % 3 ? 0 : r() % 10);
				memcpy(s, &a, sizeof a);
				sil = sol = sizeof a;
			}
			break;
		case AGPU_DEVICE_INFO: case AGPU_GET_ZCULL_INFO: sol = pick({ sol, sizeof(agpu_device_info), sizeof(agpu_zcull_info) }); break;
		default:
			break;
		}
		results += h->call(sel, in, nin, s, sil, out, nout, o, sol) == kIOReturnSuccess;
		if (r() % 50 == 0) {
			Buffer b;
			b.mapHandle = value();
			if (!h->map(b)) h->unmap(b);
		}
		if (i % 500 == 0) {
			const uint32_t v = uint32_t(i + 1);
			CHECK(!good.draw({ good.store(3, v) }) && !good.finish() && good.at(3) == v);
		}
	}
	delete h;
	CHECK(results > 200);		// it did reach the insides
	CHECK(!good.draw({ good.store(3, 99) }) && !good.finish() && good.at(3) == 99);
	g9SetLimit(m.core, 100000000000ull);
}

// the limits were set from the boot arguments by the first connection
void limits(Machine &m)
{
	Drawer p(m);
	Buffer b;
	CHECK(p.boNew(128ull << 20, &b) == kIOReturnNoResources);
	std::vector<int> chans(8);
	int got = 1;		// the drawer's own
	for (int &c : chans) got += !p.chanAlloc(&c);
	CHECK(got == 4);
	std::vector<std::unique_ptr<Program>> own;
	int opened = 1;
	for (int i = 0; i < 8; i++) {
		own.emplace_back(new Program(m, p.task));
		opened += own.back()->uc != nullptr;
	}
	CHECK(opened == 4);
	own.clear();
	// the core's 127 slots are fewer than the client's limit for all programs: the last ones hear so at VM_INIT
	std::vector<std::unique_ptr<Program>> all;
	int inits = 1;
	IOReturn full = 0;
	for (int i = 0; i < 160; i++) {
		all.emplace_back(new Program(m));
		if (!all.back()->uc) continue;
		const IOReturn rc = all.back()->vmInit();
		if (rc) full = rc; else inits++;
	}
	CHECK(inits == G9_CLIENTS && full == kIOReturnNoMemory);
}

void sleeps(Machine &m)
{
	Drawer p(m);
	CHECK(!p.draw({ p.store(0, 1) }));
	m.power(1);
	CHECK(!p.draw({ p.store(1, 2) }));
	{
		std::lock_guard<std::recursive_mutex> l(m.m);
		m.chip.powerLoss();
	}
	CHECK(p.finish(20000000) == kIOReturnTimeout);
	m.power(2);
	CHECK(!p.finish() && p.at(0) == 1 && p.at(1) == 2);
}

// last: the chip stops answering; what it was given stays
void lost(Machine &m, long &kept)
{
	g9SetLimit(m.core, 100000000);
	Drawer p(m);
	{
		std::lock_guard<std::recursive_mutex> l(m.m);
		m.chip.resetStuck = true;
	}
	CHECK(!p.draw({ p.endless() }));
	CHECK(p.finish() == LOST_WAIT);
	CHECK(p.param(ANX_PARAM_DEVICE_LOST) == 1);
	CHECK(p.exec(p.ch, {}) == kIOReturnNoDevice);
	CHECK(p.bind(AGPU_VM_BIND_OP_UNMAP, 0, DATA, PAGE) == kIOReturnNoDevice);
	p.unmap(p.batch);
	p.unmap(p.data);
	p.close();
	Program q(m);
	CHECK(!q.uc);
	kept = 2;
}

struct Test { const char *name; void (*fn)(Machine &); };
#define T(n) { #n, n }
const Test tests[] = { T(refusals), T(two_programs), T(many_entries), T(hangs), T(killed_programs), T(freed_channel), T(close_under_load), T(hostile),
                       T(limits), T(sleeps) };

}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	alarm(50);
	bootArg("nvc_lim_sys", 64);
	bootArg("nvc_lim_chan", 4);
	bootArg("nvc_lim_conn", 4);
	static Machine m;
	if (!m.start(100000)) return 1;
	CHECK(gpuclient_init());
	gpu.up = true;
	long kept = 0;
	for (const Test &t : tests) {
		if (argc > 1 && !strstr(t.name, argv[1])) continue;
		const int before = fails;
		const uint64_t t0 = mk_now_ns();
		t.fn(m);
		CHECK(settled());
		printf("%s  %s%s", fails == before ? "ok" : "FAIL", t.name, getenv("G9_TIMES") ? "" : "\n");
		if (getenv("G9_TIMES")) printf(" %llu ms\n", (unsigned long long)((mk_now_ns() - t0) / 1000000));
	}
	if (argc == 1) {
		const int before = fails;
		lost(m, kept);
		CHECK(settled(kept));
		usleep(100000);
		CHECK(buffers == kept);		// and stays
		printf("%s  lost_chip\n", fails == before ? "ok" : "FAIL");
	}
	CHECK(m.stop() == (kept ? G9_ELOST : G9_OK));
	m.verify(kept != 0);
	printf("client_test: %d failures\n", fails.load());
	fflush(stdout);
	_exit(fails != 0);		// the client's threads never end
}
