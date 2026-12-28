// start_store.h says what this is. The file work follows NVClean's persist.cpp: the file is held by a use count only and taken with
// vnode_getwithvid around each access, so a shutdown can unmount its volume; a write counts once the drive has emptied its cache.
// The lock guards the mailbox alone and is never held around file work.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include "kext.h"
#include "start_record.h"
#include "start_store.h"

namespace {

constexpr size_t SIZE = sizeof(g9start::Note);
const char kPath[] = "/private/var/db/anathema-gen9.state";
constexpr uint64_t OPEN_NS = 30000000000ull;	// the Data volume may still be on its way
constexpr uint64_t WRITE_NS = 10000000000ull;

struct Box {
	IOLock *lock;
	bool wantLoad, dead;
	uint8_t got[SIZE + 1];		// one more: a longer file is not a note
	size_t gotN;
	int loaded;
	uint8_t next[SIZE];
	uint64_t asked, finished;	// numbers of the notes to write
	int result;			// of note `finished`
	uint64_t due;			// when what is under way is overdue
} box;

// the store thread's alone
vnode_t file;
uint32_t fileVid;
vfs_context_t ctx;

bool openFile()
{
	const uint64_t start = mk_now_ns();
	for (;;) {
		// O_CREAT also to read: only a volume that takes writes can say "there is no note"
		const int e = vnode_open(kPath, O_CREAT | FREAD | FWRITE, 0600, 0, &file, ctx);
		if (!e) break;
		const bool hopeless = e == ENOSPC || e == EDQUOT || e == EISDIR || e == EINVAL || e == ELOOP || e == EIO;
		if (hopeless || mk_now_ns() - start > OPEN_NS - 2000000000ull) {
			mk_log("start note: %s cannot be opened for reading and writing (error %d)", kPath, e);
			return false;
		}
		IOSleep(50);			// with anxgen9=3 the window server is about to start
	}
	const bool regular = vnode_isreg(file);
	fileVid = vnode_vid(file);
	if (regular) vnode_put(file);		// the open's use count stays
	else vnode_close(file, FREAD | FWRITE, ctx);
	return regular;
}

bool transfer(uint8_t *buf, size_t len, int dir, size_t *moved)
{
	if (vnode_getwithvid(file, fileVid)) return false;
	int e = ENOMEM;
	if (uio_t u = uio_create(1, 0, UIO_SYSSPACE, dir)) {
		uio_addiov(u, CAST_USER_ADDR_T(buf), len);
		e = dir == UIO_WRITE ? VNOP_WRITE(file, u, IO_SYNC, ctx) : VNOP_READ(file, u, 0, ctx);
		*moved = len - (size_t)uio_resid(u);
		uio_free(u);
	}
	// without this the note may sit in the drive's cache while the chip hangs the PC: then it counts as not written
	if (!e && dir == UIO_WRITE) e = VNOP_IOCTL(file, F_FULLFSYNC, nullptr, 0, ctx);
	vnode_put(file);
	if (e) mk_log("start note: %s failed (%d)", dir == UIO_WRITE ? "write" : "read", e);
	return !e;
}

void storeThread(void *)
{
	ctx = vfs_context_create(nullptr);
	bool opened = false;
	IOLockLock(box.lock);
	for (;;) {
		if (box.wantLoad) {
			box.wantLoad = false;
			IOLockUnlock(box.lock);
			uint8_t b[SIZE + 1] = {};
			size_t n = 0;
			opened = ctx && openFile();
			const bool ok = opened && transfer(b, sizeof(b), UIO_READ, &n);
			IOLockLock(box.lock);
			memcpy(box.got, b, sizeof(b));
			box.gotN = n;
			box.loaded = ok ? 1 : -1;
			box.due = 0;
		} else if (box.finished < box.asked) {
			const uint64_t number = box.asked;
			uint8_t b[SIZE];
			memcpy(b, box.next, SIZE);
			box.due = mk_now_ns() + WRITE_NS;
			IOLockUnlock(box.lock);
			size_t n = 0;
			const bool ok = opened && transfer(b, SIZE, UIO_WRITE, &n) && n == SIZE;
			IOLockLock(box.lock);
			box.finished = number;
			box.result = ok ? 1 : -1;
			box.due = 0;
		} else {
			IOLockSleep(box.lock, &box, THREAD_UNINT);
		}
	}
}

// lock held: what has taken too long is given up for good
void overdue()
{
	if (box.due && mk_now_ns() > box.due && !box.dead) {
		box.dead = true;
		mk_log("start note: the disk does not answer");
	}
}

int doneLocked()
{
	overdue();
	if (box.dead) return -1;
	if (box.finished != box.asked) return 0;
	return box.asked ? box.result : 1;		// nothing to write is nothing to wait for
}

}

bool start_store_init(void)
{
	if (!box.lock) box.lock = IOLockAlloc();
	return box.lock && !mk_thread_start(storeThread, nullptr);
}

void start_store_load(void)
{
	IOLockLock(box.lock);
	box.wantLoad = true;
	box.due = mk_now_ns() + OPEN_NS;
	IOLockWakeup(box.lock, &box, false);
	IOLockUnlock(box.lock);
}

int start_store_loaded(uint8_t *buf, size_t cap, size_t *n)
{
	IOLockLock(box.lock);
	overdue();
	int r = box.dead ? -1 : box.loaded;
	if (r > 0) {
		*n = box.gotN < cap ? box.gotN : cap;
		memcpy(buf, box.got, *n);
	}
	IOLockUnlock(box.lock);
	return r;
}

void start_store_write(const uint8_t *note)
{
	IOLockLock(box.lock);
	memcpy(box.next, note, SIZE);
	box.asked++;
	if (!box.due) box.due = mk_now_ns() + WRITE_NS;
	IOLockWakeup(box.lock, &box, false);
	IOLockUnlock(box.lock);
}

int start_store_done(void)
{
	IOLockLock(box.lock);
	const int r = doneLocked();
	IOLockUnlock(box.lock);
	return r;
}

void start_store_wait(uint32_t ms)
{
	const uint64_t until = mk_now_ns() + ms * 1000000ull;
	while (!start_store_done() && mk_now_ns() < until) IOSleep(10);
}
