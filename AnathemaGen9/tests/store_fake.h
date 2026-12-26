// Stand-ins for what kext/start_store.cpp takes from the kernel: a lock, a thread, the clock and one file. run.sh makes headers of
// the kernel's names that include this. The file and its faults are in store_test.cpp.
// SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct IOLock;
IOLock *IOLockAlloc(void);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockSleep(IOLock *, void *, int);
void IOLockWakeup(IOLock *, void *, bool);
void IOSleep(unsigned ms);
#define THREAD_UNINT 0

typedef struct vnode *vnode_t;
typedef struct fake_ctx *vfs_context_t;
typedef struct fake_uio *uio_t;
enum { FK_CREAT = 1 };
#define O_CREAT FK_CREAT
#define FREAD 2
#define FWRITE 4
#define IO_SYNC 8
#define F_FULLFSYNC 51
#define UIO_SYSSPACE 0
#define UIO_READ 0
#define UIO_WRITE 1
#ifndef CAST_USER_ADDR_T		// the host's headers may have their own
#define CAST_USER_ADDR_T(p) (reinterpret_cast<uintptr_t>(p))
#endif

vfs_context_t vfs_context_create(void *);
int vnode_open(const char *, int, int, int, vnode_t *, vfs_context_t);
int vnode_close(vnode_t, int, vfs_context_t);
int vnode_isreg(vnode_t);
uint32_t vnode_vid(vnode_t);
int vnode_getwithvid(vnode_t, uint32_t);
void vnode_put(vnode_t);
int VNOP_READ(vnode_t, uio_t, int, vfs_context_t);
int VNOP_WRITE(vnode_t, uio_t, int, vfs_context_t);
int VNOP_IOCTL(vnode_t, unsigned long, char *, int, vfs_context_t);
uio_t uio_create(int, long long, int, int);
void uio_addiov(uio_t, uintptr_t, size_t);
size_t uio_resid(uio_t);
void uio_free(uio_t);

typedef void mk_thread_fn(void *);
extern "C" {
void mk_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t mk_now_ns(void);
int mk_thread_start(mk_thread_fn *, void *);
}
