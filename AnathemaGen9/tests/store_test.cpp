// The kext's side of the safe start, kext/start_store.cpp and kext/start_wire.cpp as they are, on a stand-in file that can fail.
// Every start of the PC is a process of its own (fork), so nothing survives it but the file.
// SPDX-License-Identifier: MIT
#include <cstdlib>
#include <initializer_list>
#include "store_fake.h"
#include "start_store.h"
#include "start_wire.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace g9start;

namespace {

enum Fault { NONE, WRITE_FAILS, WRITE_SHORT, WRITE_TORN, FLUSH_FAILS, READ_FAILS, OPEN_NEVER, OPEN_LATE, WRITE_HANGS };
struct Disk { uint8_t data[64]; size_t len; int fault, opens; } *disk;		// shared between the starts
std::atomic<uint64_t> skipped{0};
std::mutex any;
std::condition_variable_any bell;

#define CHECK(x) do { if (!(x)) { printf("FAIL  line %d: %s\n", __LINE__, #x); _exit(1); } } while (0)

}

// ---- the stand-ins --------------------------------------------------------------------------------------------------------
struct IOLock { std::mutex m; };
struct vnode { int x; };
struct fake_uio { uint8_t *p; size_t len, resid; long long at; };
IOLock *IOLockAlloc(void) { return new IOLock; }
void IOLockLock(IOLock *l) { l->m.lock(); }
void IOLockUnlock(IOLock *l) { l->m.unlock(); }
void IOLockSleep(IOLock *l, void *, int) { bell.wait_for(l->m, std::chrono::milliseconds(1)); }
void IOLockWakeup(IOLock *, void *, bool) { bell.notify_all(); }
extern "C" uint64_t mk_now_ns(void)
{
	return (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count() + skipped;
}
void IOSleep(unsigned ms) { skipped += ms * 1000000ull; usleep(100); }
extern "C" void mk_log(const char *fmt, ...)
{
	if (!getenv("G9_SIM_LOG")) return;
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	puts("");
}
extern "C" int mk_thread_start(mk_thread_fn *fn, void *arg) { std::thread(fn, arg).detach(); return 0; }
vfs_context_t vfs_context_create(void *) { static int x; return reinterpret_cast<vfs_context_t>(&x); }
int vnode_open(const char *, int flags, int, int, vnode_t *v, vfs_context_t)
{
	static vnode file;
	CHECK(flags & O_CREAT);		// a volume that takes no writes must not look like "no note"
	if (disk->fault == OPEN_NEVER || (disk->fault == OPEN_LATE && disk->opens++ < 20)) return EROFS;
	*v = &file;
	return 0;
}
int vnode_close(vnode_t, int, vfs_context_t) { return 0; }
int vnode_isreg(vnode_t) { return 1; }
uint32_t vnode_vid(vnode_t) { return 7; }
int vnode_getwithvid(vnode_t, uint32_t vid) { return vid == 7 ? 0 : ENOENT; }
void vnode_put(vnode_t) {}
uio_t uio_create(int, long long at, int, int) { return new fake_uio{nullptr, 0, 0, at}; }
void uio_addiov(uio_t u, uintptr_t p, size_t n) { u->p = reinterpret_cast<uint8_t *>(p); u->len = u->resid = n; }
size_t uio_resid(uio_t u) { return u->resid; }
void uio_free(uio_t u) { delete u; }
int VNOP_READ(vnode_t, uio_t u, int, vfs_context_t)
{
	if (disk->fault == READ_FAILS) return EIO;
	const size_t n = disk->len < u->len ? disk->len : u->len;
	memcpy(u->p, disk->data, n);
	u->resid = u->len - n;
	return 0;
}
int VNOP_WRITE(vnode_t, uio_t u, int flags, vfs_context_t)
{
	CHECK(flags & IO_SYNC);
	if (disk->fault == WRITE_FAILS) return EIO;
	if (disk->fault == WRITE_HANGS) {
		skipped += 11000000000ull;
		for (;;) usleep(1000);
	}
	const size_t n = disk->fault == WRITE_SHORT || disk->fault == WRITE_TORN ? u->len / 2 : u->len;
	memcpy(disk->data, u->p, n);
	if (disk->len < n) disk->len = n;
	u->resid = u->len - n;
	return disk->fault == WRITE_TORN ? EIO : 0;
}
int VNOP_IOCTL(vnode_t, unsigned long what, char *, int, vfs_context_t)
{
	CHECK(what == F_FULLFSYNC);
	return disk->fault == FLUSH_FAILS ? EIO : 0;
}

// ---- the service's stand-in ------------------------------------------------------------------------------------------------
namespace {

struct Pc {
	Wire w{};
	Host h;
	int alive = 0, offers = 0, takes = 0, kills = 0, watching = 0;
	uint32_t jobs = 0;	// frames on the screen since watch
	bool touch = false;
	explicit Pc(uint32_t mode = 3)
	{
		h = Host{this, [](void *c, int pid) { return pid == static_cast<Pc *>(c)->alive; },
		         [](void *c) { static_cast<Pc *>(c)->watching++; static_cast<Pc *>(c)->jobs = 0; },
		         [](void *c) { return static_cast<Pc *>(c)->jobs; }, [](void *c) { static_cast<Pc *>(c)->offers++; },
		         [](void *c, const char *) { static_cast<Pc *>(c)->takes++; },
		         [](void *c, int pid) { static_cast<Pc *>(c)->kills++; static_cast<Pc *>(c)->alive = 0; (void)pid; }};
		wireBegin(&w, h, "aaaaaaaaaaaaaaaa", mode);
	}
	void step(int pid = 0, bool lost = false, bool noVk = false) { touch |= wireStep(&w, h, pid, mk_now_ns(), lost, noVk); }
	// lets the disk's thread finish: until the answer is there, or the chip is left alone
	bool boot()
	{
		for (int i = 0; i < 100000 && !touch && !(w.stage == 2 && w.machine.phase == OFF); i++) step(), usleep(100);
		CHECK(touch || (w.stage == 2 && w.machine.phase == OFF));
		return touch;
	}
	void settle() { for (int i = 0; i < 100 && !start_store_done(); i++) usleep(100); step(); }
	void later(uint64_t s) { skipped += s * 1000000000ull; step(); settle(); }
	void proofs(bool ok, Use use) { wireProofs(&w, h, ok, use, mk_now_ns()); settle(); }
	void ask(int pid) { alive = pid; step(pid); }
};

Note onDisk()
{
	Note n{};
	CHECK(decode(disk->data, disk->len, &n));
	return n;
}

// one start of the PC: what it does, then the power goes
template <class F> void start(const char *what, F f, int fault = NONE)
{
	disk->fault = fault;
	disk->opens = 0;
	fflush(stdout);
	const pid_t p = fork();
	if (!p) {
		f();
		_exit(0);
	}
	int st = 0;
	waitpid(p, &st, 0);
	if (st) {
		printf("FAIL  %s\n", what);
		exit(1);
	}
}
void fresh() { memset(disk, 0, sizeof(*disk)); }
void touches() { start("touches", [] { Pc pc; CHECK(pc.boot()); CHECK(onDisk().state == TRYING); }); }
void leaves(int fault = NONE) { start("leaves the chip alone", [] { Pc pc; CHECK(!pc.boot()); CHECK(!pc.offers); }, fault); }

}

int main()
{
	disk = static_cast<Disk *>(mmap(nullptr, sizeof(Disk), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0));

	// a good start, then the chip is lost
	start("a good start", [] {
		Pc pc;
		CHECK(pc.boot() && onDisk().state == TRYING);
		pc.proofs(true, USE_DESKTOP);
		CHECK(pc.offers == 1);
		pc.ask(100);
		CHECK(pc.watching == 1 && !pc.w.machine.picture);
		pc.jobs = 1;
		pc.step();
		CHECK(pc.w.machine.picture);
		pc.later(121);
		CHECK(onDisk().state == SETTLED && !onDisk().failures);
		pc.step(0, true);
		pc.settle();
		CHECK(pc.takes == 1 && pc.kills == 1 && onDisk().state == TRYING);
	});
	leaves();
	touches();
	// hangs in the proofs: one start off, one try, and off for good
	fresh();
	touches();
	leaves();
	touches();
	leaves();
	leaves();
	// the first write of a start fails in every way a write can
	for (int fault : {WRITE_FAILS, WRITE_SHORT, WRITE_TORN, FLUSH_FAILS, WRITE_HANGS, READ_FAILS, OPEN_NEVER}) {
		fresh();
		leaves(fault);
		if (fault == WRITE_SHORT || fault == WRITE_TORN) leaves();	// half a note: damaged, one start
		if (fault == FLUSH_FAILS) leaves();				// it did reach the file: taken as a failure
		touches();
	}
	// the same over a settled note: a torn write must not leave something that reads as settled and allows a touch
	for (int fault : {WRITE_FAILS, WRITE_SHORT, WRITE_TORN}) {
		fresh();
		start("settles", [] { Pc pc; CHECK(pc.boot()); pc.proofs(true, USE_NONE); CHECK(onDisk().state == SETTLED); });
		leaves(fault);
		start("after a bad write over a settled note", [] {
			Pc pc;
			Note n;
			const bool whole = decode(disk->data, disk->len, &n);
			CHECK(pc.boot() == whole);
		});
	}
	fresh();
	start("a volume that comes late", [] { Pc pc; CHECK(pc.boot()); }, OPEN_LATE);
	// proofs that fail with the PC going on
	fresh();
	start("failed proofs", [] { Pc pc; CHECK(pc.boot()); pc.proofs(false, USE_NONE); CHECK(onDisk().state == REFUSED && !pc.offers); });
	leaves();
	start("by hand", [] { Pc pc(2); CHECK(pc.boot()); });
	// a proper shutdown: the note is written before the call returns
	fresh();
	start("shutdown", [] {
		Pc pc;
		CHECK(pc.boot());
		pc.proofs(true, USE_DESKTOP);
		wireShutdown(&pc.w, pc.h);
		CHECK(onDisk().state == SETTLED);
	});
	touches();
	// the window server dies again and again
	fresh();
	start("a crash loop", [] {
		Pc pc;
		CHECK(pc.boot());
		pc.proofs(true, USE_DESKTOP);
		for (int i = 0; i < 3; i++) {
			pc.ask(200 + i);
			pc.alive = 0;
			pc.later(1);
		}
		CHECK(pc.takes == 1 && !mayOpen(&pc.w.machine) && onDisk().state == TRYING);
		pc.ask(300);		// one that had its pipes open already
		CHECK(pc.kills == 1);
	});
	// jobs finish and no frame reaches the screen: never settled, taken after the limit
	fresh();
	start("no frame", [] {
		Pc pc;
		CHECK(pc.boot());
		pc.proofs(true, USE_DESKTOP);
		pc.ask(100);
		for (int i = 0; i < 4; i++) pc.later(60);
		CHECK(pc.takes == 1 && pc.kills == 1 && onDisk().state == TRYING);
	});
	fresh();
	start("no Vulkan", [] {
		Pc pc;
		CHECK(pc.boot());
		pc.proofs(true, USE_DESKTOP);
		pc.ask(100);
		pc.step(0, false, true);
		pc.settle();
		pc.ask(100);
		CHECK(pc.takes == 1 && !pc.kills && onDisk().state == TRYING);
	});
	leaves();
	printf("ok  the kext's side: note file and wiring\n");
	return 0;
}
