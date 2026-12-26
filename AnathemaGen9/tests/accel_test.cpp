// accel_g9 (accel.h) on the core and the simulated chip: every call, wrong arguments, a full queue, 512 entries in one push, hangs,
// unmap and close under load, a lost chip, sleep, the core going away, and the border of the global table (g9_border.h).
// An argument runs only the tests whose name has it.
// SPDX-License-Identifier: MIT
#include "host.h"
#include "../g9_border.h"

using namespace host;
using g9sim::Buf;
using g9sim::Cmds;

namespace {

constexpr uint64_t BATCH = 0x100000, DATA = 0x200000, PAGE = 4096;
std::atomic<int> notified{0};

// memory of a program: pages of the model's, the list of them as the client hands it over
struct Mem {
	std::vector<Buf> pages;
	nvc_accel_bo *bo = nullptr;
	Mem(Machine &m, nvc_accel_conn *c, uint32_t n = 1) {
		std::vector<uint64_t> bus;
		for (uint32_t i = 0; i < n; i++) { pages.push_back(m.page()); bus.push_back(pages.back().bus); }
		CHECK(nvc_accel_bo_pages(c, bus.data(), n, 1, &bo) == AGPU_OK);
	}
	uint32_t *cpu(uint32_t page = 0) { return pages[page].cpu; }
};

// a connection with a buffer of batches and a page of data, as a program sets itself up
struct Prog {
	Machine &m;
	nvc_accel_conn *c = nullptr;
	nvc_accel_chan *ch = nullptr;
	std::unique_ptr<Mem> batch, data;
	uint32_t slot = 0;
	uint64_t last = 0;
	explicit Prog(Machine &machine) : m(machine) {
		CHECK(nvc_accel_open(&c) == AGPU_OK);
		CHECK(nvc_accel_vm_init(c, 1ull << 40, 1ull << 30) == AGPU_OK);
		batch.reset(new Mem(m, c, 8));
		data.reset(new Mem(m, c));
		CHECK(nvc_accel_map(c, batch->bo, 0, BATCH, 8 * PAGE, 0) == AGPU_OK);
		CHECK(nvc_accel_map(c, data->bo, 0, DATA, PAGE, 0) == AGPU_OK);
		ch = channel();
	}
	nvc_accel_chan *channel() {
		nvc_accel_chan *h = nullptr;
		CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, nullptr, nullptr, 0, &h) == AGPU_OK);
		return h;
	}
	agpu_exec_push put(const Cmds &k) {
		const uint32_t n = slot++ % 256, *d = k.d.data();		// 128 bytes each
		CHECK(k.d.size() <= 32);
		for (size_t i = 0; i < k.d.size(); i++) m.poke(batch->cpu(n / 32) + (n % 32) * 32 + i, d[i]);
		return { BATCH + n * 128, (uint32_t)k.d.size() * 4, 0 };
	}
	agpu_exec_push store(uint32_t at, uint32_t v) { Cmds k; k.store(DATA + 4 * at, v).end(); return put(k); }
	agpu_exec_push gate(uint32_t at) { Cmds k; k.waitFor(DATA + 4 * at, 1).end(); return put(k); }
	agpu_exec_push endless() { Cmds k; k.start(BATCH + (slot % 256) * 128).noop(); return put(k); }
	int push(const std::vector<agpu_exec_push> &p, nvc_accel_chan *on = nullptr) {
		uint64_t seq = 0;
		const int rc = nvc_accel_chan_push(on ? on : ch, p.data(), (uint32_t)p.size(), &seq);
		if (!rc) last = seq;
		return rc;
	}
	// until the channel has finished value, or says it never will
	bool wait(uint64_t value = 0, nvc_accel_chan *on = nullptr) {
		if (!on) on = ch;
		if (!value) value = last;
		for (int i = 0; i < 100000; i++) {
			if (nvc_accel_chan_completed(on) >= value) return true;
			if (nvc_accel_chan_error(on)) return nvc_accel_chan_completed(on) >= value;
			usleep(100);
		}
		return false;
	}
	bool dead() {
		for (int i = 0; i < 50000 && !nvc_accel_chan_error(ch); i++) usleep(100);
		return nvc_accel_chan_error(ch);
	}
	uint32_t at(uint32_t i) { return m.peek(data->cpu() + i); }
	void open(uint32_t i) { m.poke(data->cpu() + i, 1); accel_g9_kick(); }
	// unmapped, then the pages go back: the model faults if the chip could still reach one
	void drop(Mem &mem, uint64_t va, int want = AGPU_OK) {
		CHECK(nvc_accel_unmap(c, va, mem.pages.size() * PAGE) == want);
		if (want == AGPU_OK)
			for (Buf &b : mem.pages) m.release(b.bus);
	}
	void end(int want = AGPU_OK) {
		if (ch) nvc_accel_chan_free(c, ch);
		drop(*batch, BATCH, want);
		drop(*data, DATA, want);
		nvc_accel_bo_free(c, batch->bo);
		nvc_accel_bo_free(c, data->bo);
		nvc_accel_close(c);
		c = nullptr;
		ch = nullptr;
	}
};

void defaults() { accel_g9_limits(10000000000ull, 10000000000ull, 2000000000ull); }

// ---- the tests ----
void without_a_core() {
	accel_g9_init();
	nvc_accel_conn *c = nullptr;
	CHECK(!nvc_accel_ready() && !nvc_accel_mock());
	CHECK(nvc_accel_open(&c) == AGPU_ENODEV && !c);
	CHECK(nvc_accel_open(nullptr) == AGPU_EINVAL);
	nvc_accel_close(nullptr);
	CHECK(accel_g9_detach() == G9_OK);
	CHECK(!accel_g9_pump());
}

void arguments() {
	Machine m;
	if (!m.start()) return;
	Prog p(m);
	nvc_accel_conn *c = p.c, *bare = nullptr;
	uint64_t v = 0, phys[2] = { p.data->pages[0].bus, p.data->pages[0].bus };
	nvc_accel_bo *bo = nullptr;
	nvc_accel_chan *ch = nullptr;
	CHECK(nvc_accel_ready());
	CHECK((nvc_accel_features() & AGPU_FEATURE_EXEC) && !(nvc_accel_features() & (AGPU_FEATURE_SPARSE | AGPU_FEATURE_TILED | AGPU_FEATURE_VRAM_MAP)));
	CHECK(nvc_accel_vram() == 0 && nvc_accel_vram_takes(12345) == 12345);
	CHECK(nvc_accel_heap_size(c, &v) == AGPU_OK && v == 2ull << 30);
	agpu_device_info di;
	CHECK(nvc_accel_device_info(c, &di) == AGPU_OK && di.vendor_id == 0x8086 && di.device_id == 0x1912 && di.vram_size == 0 &&
	      di.platform == AGPU_PLATFORM_IGP && strstr(di.name, "Skylake"));
	CHECK(nvc_accel_device_info(c, nullptr) == AGPU_EINVAL);
	CHECK(nvc_accel_getparam(c, AGPU_PARAM_PCI_DEVICE, &v) == AGPU_OK && v == 0x1912);
	CHECK(nvc_accel_getparam(c, AGPU_PARAM_VA_BITS, &v) == AGPU_OK && v == 48);
	CHECK(nvc_accel_getparam(c, AGPU_PARAM_GPFIFO_ENTRIES, &v) == AGPU_OK && v == 514);
	for (uint64_t param : { 0ull, 13ull, 14ull, 999ull, ~0ull }) CHECK(nvc_accel_getparam(c, param, &v) == AGPU_EINVAL);
	uint32_t n = 7, cls[4];
	CHECK(nvc_accel_class_list(c, AGPU_ENGINE_3D, cls, 4, &n) == AGPU_ENOSYS && n == 0);
	agpu_zcull_info z;
	CHECK(nvc_accel_zcull_info(c, &z) == AGPU_ENOSYS);
	CHECK(nvc_accel_bo_vram(c, 4096, 4096, 0, &bo) == AGPU_ENOSPC && !bo);
	CHECK(nvc_accel_sparse(c, 0x10000, 4096, 1) == AGPU_ENOSYS);
	CHECK(nvc_accel_mapped(c, DATA, 4096) == 0);
	CHECK(nvc_accel_bo_pages(c, phys, 0, 1, &bo) == AGPU_EINVAL && !bo);
	CHECK(nvc_accel_bo_pages(c, nullptr, 1, 1, &bo) == AGPU_EINVAL);
	uint64_t odd = phys[0] + 8, high = 1ull << 40;
	CHECK(nvc_accel_bo_pages(c, &odd, 1, 1, &bo) == AGPU_EINVAL && nvc_accel_bo_pages(c, &high, 1, 1, &bo) == AGPU_EINVAL);
	CHECK(nvc_accel_vm_init(c, 1ull << 40, 4096) == AGPU_EINVAL);		// twice
	CHECK(nvc_accel_open(&bare) == AGPU_OK);
	CHECK(nvc_accel_vm_init(bare, 0, 4096) == AGPU_EINVAL && nvc_accel_vm_init(bare, 4097, 4096) == AGPU_EINVAL);
	CHECK(nvc_accel_vm_init(bare, 1ull << 47, 1ull << 48) == AGPU_EINVAL && nvc_accel_vm_init(bare, ~4095ull, 4096) == AGPU_EINVAL);
	CHECK(nvc_accel_map(bare, p.data->bo, 0, DATA, PAGE, 0) == AGPU_EINVAL);		// no address space yet
	CHECK(nvc_accel_unmap(bare, DATA, PAGE) == AGPU_EINVAL);
	CHECK(nvc_accel_chan_alloc(bare, AGPU_ENGINE_RUNLIST_GR, nullptr, nullptr, 0, &ch) == AGPU_ENOTREADY && !ch);
	nvc_accel_close(bare);
	const uint64_t va = 0x400000;
	CHECK(nvc_accel_map(c, p.data->bo, 0, va, PAGE, 3) == AGPU_ENOSYS);		// a kind
	CHECK(nvc_accel_map(c, p.data->bo, 1, va, PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, 0, va + 1, PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, 0, va, 0, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, PAGE, va, PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, 0, va, 2 * PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, ~4095ull, va, PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, 0, 1ull << 48, PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, 0, (1ull << 48) - PAGE, 2 * PAGE, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_map(c, p.data->bo, 0, DATA, PAGE, 0) == AGPU_EINVAL);		// over a mapping
	CHECK(nvc_accel_unmap(c, DATA + 1, PAGE) == AGPU_EINVAL && nvc_accel_unmap(c, DATA, 0) == AGPU_EINVAL);
	CHECK(nvc_accel_unmap(c, 1ull << 48, PAGE) == AGPU_EINVAL);
	CHECK(nvc_accel_unmap(c, va, PAGE) == AGPU_OK);		// nothing there
	CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_CE, nullptr, nullptr, 0, &ch) == AGPU_ENOSYS);
	CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_NVDEC, nullptr, nullptr, 0, &ch) == AGPU_ENOSYS);
	CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, cls, 1, &ch) == AGPU_ENOSYS && !ch);
	CHECK(p.push({ { BATCH + 4, 8, 0 } }) == AGPU_EINVAL);		// 8 byte alignment
	CHECK(p.push({ { BATCH, 10, 0 } }) == AGPU_EINVAL && p.push({ { BATCH, 2, 0 } }) == AGPU_EINVAL);		// multiples of 4
	CHECK(p.push({ { BATCH, 0xfffffffc, 0 } }) == AGPU_EINVAL);		// would round to nothing
	CHECK(p.push({ { (1ull << 48) - 8, 12, 0 } }) == AGPU_EINVAL);
	CHECK(p.push({ { BATCH, 0, 0 } }) == AGPU_EINVAL);
	CHECK(p.push({ { 1ull << 48, 8, 0 } }) == AGPU_EINVAL);
	CHECK(p.push({ { BATCH, 8, 4 } }) == AGPU_EINVAL);
	CHECK(p.push({ p.store(0, 1), { BATCH + 4, 8, 0 } }) == AGPU_EINVAL);		// one bad entry: nothing of it runs
	CHECK(p.push(std::vector<agpu_exec_push>(515, p.store(0, 1))) == AGPU_EINVAL);
	CHECK(nvc_accel_chan_completed(p.ch) == 0 && m.count("client-batch") == 0);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

void basics() {
	Machine m;
	if (!m.start()) return;
	nvc_accel_set_notify([] { notified++; });
	Prog p(m);
	CHECK(nvc_accel_chan_room(p.ch) >= 514);
	CHECK(p.push({ p.store(0, 11) }) == AGPU_OK && p.last == 1 && p.wait());
	CHECK(p.at(0) == 11 && notified > 0);
	CHECK(p.push({}) == AGPU_OK && p.last == 2 && p.wait());		// nothing out: done at once
	CHECK(p.push({ p.gate(1), p.store(2, 22) }) == AGPU_OK);
	const uint64_t work = p.last;
	CHECK(p.push({}) == AGPU_OK);					// behind work: not before it
	usleep(3000);
	CHECK(nvc_accel_chan_completed(p.ch) == 2);
	p.open(1);
	CHECK(p.wait() && nvc_accel_chan_completed(p.ch) == work + 1 && p.at(2) == 22);
	// two channels of one connection, each with its own numbers
	nvc_accel_chan *other = p.channel();
	uint64_t seq = 0;
	agpu_exec_push one = p.store(3, 33);
	CHECK(nvc_accel_chan_push(other, &one, 1, &seq) == AGPU_OK && seq == 1 && p.wait(seq, other));
	CHECK(p.at(3) == 33);
	nvc_accel_chan_dump(other, "test");
	nvc_accel_chan_free(p.c, other);
	CHECK(!nvc_accel_chan_error(p.ch));
	nvc_accel_set_notify(nullptr);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

// va_len is any multiple of 4: what a user space driver rounds to
void odd_lengths() {
	Machine m;
	if (!m.start()) return;
	Prog p(m);
	std::vector<agpu_exec_push> v;
	for (uint32_t i = 0; i < 20; i++) {
		agpu_exec_push e = p.store(i, i + 1);
		e.va_len -= 4;				// without the padding behind its end
		CHECK(e.va_len % 8 == 4);
		v.push_back(e);
	}
	CHECK(p.push(v) == AGPU_OK && p.wait());
	CHECK(p.at(0) == 1 && p.at(19) == 20);
	agpu_exec_push four = p.store(20, 21);
	four.va_len = 4;				// shorter than the batch, which ends itself
	CHECK(p.push({ four }) == AGPU_OK && p.wait() && p.at(20) == 21);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

// SPEC D11: the chip's numbers, and whether this connection has lost its device
void params() {
	Machine m;
	if (!m.start(100)) return;
	Prog a(m), b(m);
	auto get = [](nvc_accel_conn *c, uint64_t p) {
		uint64_t v = ~0ull;
		return nvc_accel_getparam(c, p, &v) == AGPU_OK ? v : ~0ull;
	};
	CHECK(get(a.c, AGPU_PARAM_DRIVER) == 9);
	CHECK(get(a.c, ANX_PARAM_SLICE_MASK) == 1 && get(a.c, ANX_PARAM_SUBSLICE_MASK) == 7 && get(a.c, ANX_PARAM_EUS) == 24);
	const uint64_t hz = get(a.c, ANX_PARAM_TIMESTAMP_HZ), t0 = get(a.c, ANX_PARAM_TIMESTAMP);
	CHECK(hz > 1000000 && hz < 100000000);
	usleep(2000);
	CHECK(get(a.c, ANX_PARAM_TIMESTAMP) > t0);
	uint64_t v = 0;
	CHECK(nvc_accel_getparam(a.c, ANX_PARAM_DEVICE_LOST + 1, &v) == AGPU_EINVAL);
	CHECK(get(a.c, ANX_PARAM_DEVICE_LOST) == 0);
	m.power(1);
	CHECK(get(a.c, ANX_PARAM_TIMESTAMP) == 0 && get(a.c, ANX_PARAM_EUS) == 24 && get(a.c, ANX_PARAM_DEVICE_LOST) == 0);
	m.power(2);
	CHECK(a.push({ a.endless() }) == AGPU_OK && a.dead());
	CHECK(get(a.c, ANX_PARAM_DEVICE_LOST) == 1 && get(b.c, ANX_PARAM_DEVICE_LOST) == 0);
	b.ch = (nvc_accel_chan_free(b.c, b.ch), nullptr);
	CHECK(b.push({}, b.ch = b.channel()) == AGPU_OK && get(b.c, ANX_PARAM_DEVICE_LOST) == 0);
	CHECK(m.stop() == G9_OK);
	CHECK(get(b.c, ANX_PARAM_DEVICE_LOST) == 1 && get(b.c, AGPU_PARAM_DRIVER) == 9);
	CHECK(nvc_accel_getparam(b.c, ANX_PARAM_EUS, &v) == AGPU_ENODEV && nvc_accel_getparam(b.c, ANX_PARAM_TIMESTAMP, &v) == AGPU_ENODEV);
	for (Prog *x : { &a, &b }) {
		x->end();
	}
	m.verify();
}

void entries_512() {
	Machine m;
	if (!m.start(1000)) return;
	Prog p(m);
	nvc_accel_chan *other = p.channel();
	std::vector<agpu_exec_push> v;
	for (uint32_t i = 0; i < 512; i++) v.push_back(p.store(i % 256, i + 1));
	CHECK(nvc_accel_chan_room(p.ch) >= 514);
	CHECK(p.push(v) == AGPU_OK && p.last == 1);
	CHECK(p.wait());
	CHECK(m.count("client-batch") == 512 && p.at(255) == 512);
	CHECK(p.push(v) == AGPU_OK && p.push(v, other) == AGPU_OK);		// more than the queue holds: the second waits for room
	CHECK(p.wait(1, other) && m.count("client-batch") == 3 * 512);
	nvc_accel_chan_free(p.c, other);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

// a push of several jobs with a bad batch in a later one: nothing of it is queued, and the channel goes on
void all_or_nothing() {
	Machine m;
	if (!m.start()) return;
	Prog p(m);
	std::vector<agpu_exec_push> v;
	for (uint32_t i = 0; i < 40; i++) v.push_back(p.store(1, 5));
	v[20].va += 4;
	CHECK(p.push(v) == AGPU_EINVAL);
	CHECK(p.push({ p.store(0, 1) }) == AGPU_OK && p.last == 1 && p.wait());
	CHECK(p.at(0) == 1 && p.at(1) == 0 && m.count("client-batch") == 1);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

// A channel freed with work still out. The program may rely on this: its other channels show the error at once and take nothing more,
// and its memory can be unmapped and freed, long before the limit of an unmap
void free_busy_channel() {
	Machine m;
	if (!m.start(100000)) return;
	Prog p(m);
	nvc_accel_chan *other = p.channel();
	CHECK(p.push({ p.gate(0) }) == AGPU_OK);
	nvc_accel_chan_free(p.c, p.ch);
	p.ch = nullptr;
	CHECK(nvc_accel_chan_error(other));
	CHECK(p.push({}, other) == AGPU_ENODEV);
	const uint64_t at = mk_now_ns();
	p.drop(*p.batch, BATCH);
	p.drop(*p.data, DATA);
	CHECK(mk_now_ns() - at < 5000000000ull);
	nvc_accel_chan_free(p.c, other);
	nvc_accel_bo_free(p.c, p.batch->bo);
	nvc_accel_bo_free(p.c, p.data->bo);
	nvc_accel_close(p.c);
	CHECK(m.stop() == G9_OK);
	m.verify();
}

// closed while asleep, with work queued: after the wake the worker gives back the core's slot and all its memory
void close_asleep() {
	Machine m;
	if (!m.start()) return;
	auto dma = [&] {
		std::lock_guard<std::recursive_mutex> l(m.m);
		return m.chip.liveDma();
	};
	const size_t before = dma();
	{
		Prog p(m);
		m.power(1);
		CHECK(p.push({ p.store(0, 1) }) == AGPU_OK);
		nvc_accel_close(p.c);
		m.power(2);
		for (Buf &b : p.batch->pages) m.release(b.bus);
		m.release(p.data->pages[0].bus);
		nvc_accel_bo_free(nullptr, p.batch->bo);
		nvc_accel_bo_free(nullptr, p.data->bo);
	}
	for (int i = 0; i < 20000 && dma() != before; i++) usleep(100);
	CHECK(dma() == before);
	std::vector<nvc_accel_conn *> all(G9_CLIENTS);
	for (nvc_accel_conn *&c : all) CHECK(nvc_accel_open(&c) == AGPU_OK && nvc_accel_vm_init(c, 1ull << 40, 4096) == AGPU_OK);
	for (nvc_accel_conn *c : all) nvc_accel_close(c);
	for (int i = 0; i < 20000 && dma() != before; i++) usleep(100);
	CHECK(dma() == before);
	CHECK(m.stop() == G9_OK);
	m.verify();
}

void full_queue() {
	Machine m;
	if (!m.start(100000)) return;
	Prog p(m);
	CHECK(p.push({ p.gate(0) }) == AGPU_OK);
	std::vector<agpu_exec_push> v(512, p.store(1, 5));
	CHECK(p.push(v) == AGPU_OK && p.push(v) == AGPU_OK);		// the queue holds two of them behind the gate
	const uint32_t room = nvc_accel_chan_room(p.ch);
	CHECK(room < 514 && room >= 2);
	// a push that doesn't fit waits; a killed program's ends, and so does its wait for room
	std::atomic<bool> kill{false};
	std::atomic<int> rc{100};
	uint32_t seen = 0;
	std::thread t([&] {
		killed = &kill;
		rc = p.push(v);
		seen = nvc_accel_chan_room(p.ch);
	});
	usleep(20000);
	CHECK(rc == 100);
	accel_g9_limits(0, 10000000000ull, 0);
	const uint64_t at = mk_now_ns();
	kill = true;
	t.join();
	CHECK(mk_now_ns() - at < 3000000000ull);		// at the abort, not at the push's limit
	CHECK(rc == AGPU_EBUSY && seen == UINT32_MAX);
	// and it gives up after its limit
	accel_g9_limits(0, 5000000, 0);
	CHECK(p.push(v) == AGPU_EBUSY);
	defaults();
	std::thread u([&] { rc = p.push(v); });
	usleep(5000);
	p.open(0);
	u.join();
	CHECK(rc == AGPU_OK && p.wait());
	CHECK(m.count("client-batch") == 1 + 3 * 512);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

void hang() {
	Machine m;
	if (!m.start(100)) return;
	Prog a(m), b(m);
	nvc_accel_chan *second = a.channel();
	CHECK(a.push({ a.store(0, 1) }) == AGPU_OK && a.wait());
	CHECK(b.push({ b.gate(0) }) == AGPU_OK);
	b.open(0);
	CHECK(a.push({ a.endless() }) == AGPU_OK);
	const uint64_t guilty = a.last;
	CHECK(a.push({ a.store(1, 2) }) == AGPU_OK);
	CHECK(b.push({ b.store(1, 7) }) == AGPU_OK);
	CHECK(a.dead());
	CHECK(nvc_accel_chan_completed(a.ch) == guilty - 1);		// what failed is never called done
	CHECK(nvc_accel_chan_error(second));
	CHECK(nvc_accel_chan_room(a.ch) == 0);
	CHECK(a.push({ a.store(2, 3) }) == AGPU_ENODEV && a.push({}) == AGPU_ENODEV);
	nvc_accel_chan *ch = nullptr;
	CHECK(nvc_accel_chan_alloc(a.c, AGPU_ENGINE_RUNLIST_GR, nullptr, nullptr, 0, &ch) == AGPU_ENODEV);
	CHECK(b.wait() && b.at(1) == 7 && !nvc_accel_chan_error(b.ch));
	CHECK(a.at(1) == 0);
	nvc_accel_chan_free(a.c, second);
	a.end();		// a dead connection's memory still comes back
	Prog c(m);
	CHECK(c.push({ c.store(0, 9) }) == AGPU_OK && c.wait() && c.at(0) == 9);
	b.end();
	c.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

void unmap_under_load() {
	Machine m;
	if (!m.start(100000)) return;
	Prog p(m);
	Mem extra(m, p.c);
	CHECK(nvc_accel_map(p.c, extra.bo, 0, 0x300000, PAGE, 0) == AGPU_OK);
	CHECK(p.push({ p.gate(0) }) == AGPU_OK);
	Cmds k;
	k.store(0x300000, 4).end();
	CHECK(p.push({ p.put(k) }) == AGPU_OK);
	std::atomic<int> unmapped{100}, pushed{100};
	std::thread u([&] { unmapped = nvc_accel_unmap(p.c, 0x300000, PAGE); });
	usleep(10000);
	CHECK(unmapped == 100);				// the job that uses it is not done
	std::thread s([&] { pushed = p.push({ p.store(1, 8) }); });
	usleep(10000);
	CHECK(pushed == 100);				// and nothing new is sent meanwhile
	p.open(0);
	u.join();
	s.join();
	CHECK(unmapped == AGPU_OK && pushed == AGPU_OK);
	CHECK(m.peek(extra.cpu()) == 4);
	m.release(extra.pages[0].bus);
	CHECK(p.wait() && p.at(1) == 8);
	// jobs that never end: after the limit the connection is given up and the pages come free
	CHECK(nvc_accel_map(p.c, extra.bo, 0, 0x300000, PAGE, 0) == AGPU_OK);		// the released page's list is stale: unmap at once
	CHECK(nvc_accel_unmap(p.c, 0x300000, PAGE) == AGPU_OK);
	accel_g9_limits(30000000, 0, 0);
	CHECK(p.push({ p.gate(2) }) == AGPU_OK);
	const uint64_t before = mk_now_ns();
	p.drop(*p.batch, BATCH);
	CHECK(mk_now_ns() - before >= 30000000 && mk_now_ns() - before < 5000000000ull);
	CHECK(nvc_accel_chan_error(p.ch) && nvc_accel_chan_completed(p.ch) == p.last - 1);
	CHECK(p.push({}) == AGPU_ENODEV);
	CHECK(nvc_accel_map(p.c, extra.bo, 0, 0x300000, PAGE, 0) == AGPU_ENODEV);
	defaults();
	nvc_accel_chan_free(p.c, p.ch);
	p.drop(*p.data, DATA);
	nvc_accel_bo_free(p.c, p.batch->bo);
	nvc_accel_bo_free(p.c, p.data->bo);
	nvc_accel_bo_free(p.c, extra.bo);
	nvc_accel_close(p.c);
	// the same for a killed program, long before the limit
	Prog q(m);
	CHECK(q.push({ q.gate(0) }) == AGPU_OK);
	accel_g9_limits(0, 0, 30000000);
	std::atomic<bool> kill{true};
	std::thread t([&] {
		killed = &kill;
		const uint64_t t0 = mk_now_ns();
		q.drop(*q.batch, BATCH);
		CHECK(mk_now_ns() - t0 < 5000000000ull);
	});
	t.join();
	defaults();
	nvc_accel_chan_free(q.c, q.ch);
	q.drop(*q.data, DATA);
	nvc_accel_bo_free(q.c, q.batch->bo);
	nvc_accel_bo_free(q.c, q.data->bo);
	nvc_accel_close(q.c);
	CHECK(m.stop() == G9_OK);
	m.verify();
}

// close with work under way, its memory still mapped: when close returns the chip can't reach it
void close_under_load() {
	Machine m;
	if (!m.start(100000)) return;
	Prog other(m);
	for (int round = 0; round < 3; round++) {
		Prog p(m);
		CHECK(p.push({ p.endless() }) == AGPU_OK);
		CHECK(p.push(std::vector<agpu_exec_push>(100, p.store(0, 1))) == AGPU_OK);
		if (round == 2) nvc_accel_chan_free(p.c, p.ch);		// the channel first: it takes its connection with it
		const uint64_t t0 = mk_now_ns();
		nvc_accel_close(p.c);
		CHECK(mk_now_ns() - t0 < 5000000000ull);
		for (Buf &b : p.batch->pages) m.release(b.bus);
		m.release(p.data->pages[0].bus);
		nvc_accel_bo_free(nullptr, p.batch->bo);
		nvc_accel_bo_free(nullptr, p.data->bo);
		CHECK(other.push({ other.store(0, 3 + round) }) == AGPU_OK && other.wait() && other.at(0) == 3u + round);
	}
	other.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

void sleep_and_wake() {
	Machine m;
	if (!m.start(1000)) return;
	Prog p(m);
	CHECK(p.push({ p.store(0, 1) }) == AGPU_OK);
	m.power(1);
	CHECK(p.push({ p.store(1, 2) }) == AGPU_OK);		// stays queued
	{
		std::lock_guard<std::recursive_mutex> l(m.m);
		m.chip.powerLoss();
	}
	accel_g9_limits(20000000, 0, 0);		// the time asleep doesn't count against it
	std::atomic<int> unmapped{100};
	std::thread u([&] { unmapped = nvc_accel_unmap(p.c, DATA + 0x100000, PAGE); });
	usleep(60000);
	CHECK(unmapped == 100 && !nvc_accel_chan_error(p.ch));
	m.power(2);
	u.join();
	CHECK(unmapped == AGPU_OK);
	defaults();
	CHECK(p.wait() && p.at(0) == 1 && p.at(1) == 2);
	// close while asleep: the worker finishes it after the wake
	Prog q(m);
	m.power(1);
	nvc_accel_close(q.c);
	m.power(2);
	for (Buf &b : q.batch->pages) m.release(b.bus);
	m.release(q.data->pages[0].bus);
	nvc_accel_bo_free(nullptr, q.batch->bo);
	nvc_accel_bo_free(nullptr, q.data->bo);
	p.end();
	usleep(10000);
	CHECK(m.stop() == G9_OK);
	m.verify();
}

void lost_chip() {
	Machine m;
	if (!m.start(100)) return;
	Prog p(m), q(m);
	Mem never(m, p.c);
	{
		std::lock_guard<std::recursive_mutex> l(m.m);
		m.chip.resetStuck = true;
	}
	CHECK(p.push({ p.endless() }) == AGPU_OK);
	CHECK(p.dead());
	CHECK(nvc_accel_chan_completed(p.ch) == 0);
	CHECK(q.dead());				// everyone's
	CHECK(!nvc_accel_ready());
	CHECK(p.push({}) == AGPU_ENODEV && q.push({}) == AGPU_ENODEV);
	CHECK(nvc_accel_unmap(p.c, BATCH, 8 * PAGE) == AGPU_ENODEV);		// never "they may be given back"
	CHECK(nvc_accel_map(p.c, p.data->bo, 0, 0x400000, PAGE, 0) == AGPU_ENODEV);
	nvc_accel_conn *c = nullptr;
	CHECK(nvc_accel_open(&c) == AGPU_ENODEV);
	CHECK(nvc_accel_bo_keep(p.batch->bo) == 1 && nvc_accel_bo_keep(never.bo) == 0 && nvc_accel_bo_keep(nullptr) == 0);
	nvc_accel_chan_free(p.c, p.ch);
	nvc_accel_chan_free(q.c, q.ch);
	nvc_accel_close(p.c);
	CHECK(m.stop() == G9_ELOST);
	// the core is gone, the chip is still not answering: what was mapped stays unsafe
	CHECK(nvc_accel_bo_keep(q.batch->bo) == 1);
	CHECK(nvc_accel_unmap(q.c, BATCH, 8 * PAGE) == AGPU_ENODEV);
	nvc_accel_close(q.c);
	nvc_accel_bo_free(nullptr, never.bo);
	for (Prog *x : { &p, &q }) {
		nvc_accel_bo_free(nullptr, x->batch->bo);
		nvc_accel_bo_free(nullptr, x->data->bo);
	}
	m.verify(true);
}

void core_goes_away() {
	Machine m;
	if (!m.start(100000)) return;
	Prog p(m), q(m);
	CHECK(p.push({ p.store(0, 1) }) == AGPU_OK && p.wait());
	CHECK(p.push({ p.endless() }) == AGPU_OK);
	std::atomic<int> rc{100};
	std::thread u([&] { rc = nvc_accel_unmap(p.c, DATA, PAGE); });
	usleep(5000);
	CHECK(rc == 100);
	CHECK(m.stop() == G9_OK);
	u.join();
	CHECK(rc == AGPU_OK);
	CHECK(nvc_accel_chan_error(p.ch) && nvc_accel_chan_error(q.ch) && nvc_accel_chan_completed(p.ch) == 1);
	CHECK(p.push({}) == AGPU_ENODEV && !nvc_accel_ready() && nvc_accel_chan_room(p.ch) == 0);
	CHECK(nvc_accel_vm_init(q.c, 1ull << 40, 4096) == AGPU_ENODEV);
	for (Buf &b : p.data->pages) m.release(b.bus);
	p.drop(*p.batch, BATCH);
	q.drop(*q.batch, BATCH);
	q.drop(*q.data, DATA);
	for (Prog *x : { &p, &q }) {
		nvc_accel_chan_free(x->c, x->ch);
		nvc_accel_bo_free(x->c, x->batch->bo);
		nvc_accel_bo_free(x->c, x->data->bo);
		nvc_accel_close(x->c);
	}
	m.verify();
}

// g9_border.h: the rules on made-up tables, and on the model's, where the core then starts from what was chosen
void border() {
	using namespace g9border;
	std::vector<uint64_t> table(262144, 0), work(2 * 262144);
	auto rd = [&](uint32_t i) { return table[i]; };
	Found f;
	CHECK(choose(262144, rd, work.data(), f) == FOUND && f.border == FLOOR && f.pictures == 0);
	for (uint32_t i = 0; i < 70000; i++) table[i] = 0x10000000ull + i * 4096ull + 1;
	for (uint32_t i = 100000; i < 262144; i++) table[i] = 0x999000 + 1;		// a filler
	CHECK(choose(262144, rd, work.data(), f) == FOUND && f.border == 73728 && f.used == 70000 && f.filled == 162144);
	table[250000] = 0x5000001;			// a picture too high: no room
	for (uint32_t i = 100000; i < 250000; i++) table[i] = 0;
	CHECK(choose(262144, rd, work.data(), f) == FULL && f.used == 250001);
	table[5] = ~0ull;
	CHECK(choose(262144, rd, work.data(), f) == MUTE);
	CHECK(choose(60000, [](uint32_t) { return 0ull; }, work.data(), f) == FULL);		// a table smaller than the floor

	g9sim::Config cfg;
	cfg.border = 2048;
	Machine m(cfg);
	const uint32_t entries = m.chip.g9cfg().entries;
	work.resize(2 * entries);
	m.chip.call();
	CHECK(choose(entries, [&](uint32_t i) { m.chip.call(); return m.chip.ops.rdPte(m.chip.ops.ctx, i); }, work.data(), f) == FOUND);
	CHECK(f.border == FLOOR && f.pictures == 2048 && f.used == 2048);
	m.chip.cfg.border = f.border;		// from here the model guards all of the display's part
	m.chip.display = m.chip.ggtt;
	if (!m.start()) return;
	Prog p(m);
	CHECK(p.push({ p.store(0, 5) }) == AGPU_OK && p.wait() && p.at(0) == 5);
	p.end();
	CHECK(m.stop() == G9_OK);
	m.verify();
}

struct Test { const char *name; void (*fn)(); };
#define T(n) { #n, n }
const Test tests[] = { T(without_a_core), T(arguments), T(basics), T(odd_lengths), T(params), T(entries_512), T(all_or_nothing), T(free_busy_channel), T(close_asleep),
                       T(full_queue), T(hang), T(unmap_under_load),
                       T(close_under_load), T(sleep_and_wake), T(lost_chip), T(core_goes_away), T(border) };

}

int main(int argc, char **argv) {
	setvbuf(stdout, nullptr, _IOLBF, 0);
	alarm(50);		// a wait without an end is a failure, not a hanging test
	int ran = 0;
	for (const Test &t : tests) {
		if (argc > 1 && !strstr(t.name, argv[1])) continue;
		const int before = fails;
		const long held = allocs;
		t.fn();
		if (strcmp(t.name, "without_a_core") && strcmp(t.name, "lost_chip")) CHECK(allocs == held);
		printf("%s  %s\n", fails == before ? "ok" : "FAIL", t.name);
		ran++;
	}
	printf("accel_test: %d tests, %d failures\n", ran, fails.load());
	return fails != 0;
}
