// Stand-ins for what accel_g9.cpp takes from the kernel, for irq_test.cpp: a lock with a wait on it, memory, the clock. run.sh makes
// headers of the kernel's names that include this.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct IOLock;
IOLock *IOLockAlloc(void);
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *, void *, bool);
int IOLockSleepDeadline(IOLock *, void *, uint64_t deadline, int how);
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *deadline);
enum { THREAD_AWAKENED = 0, THREAD_INTERRUPTED = 2, THREAD_UNINT = 0, THREAD_ABORTSAFE = 2, kMicrosecondScale = 1000 };
#define IOMalloc(n) malloc(n)
#define IOMallocZero(n) calloc(1, n)
#define IOFree(p, n) free(p)
