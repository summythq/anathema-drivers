// g9: the render engine of Intel's 9th generation graphics, portable core. The interface only; SPEC.md says what each part has to do.
// The caller serialises all calls (one lock). Nothing here calls an operating system: G9Ops supplies registers, memory and time, from the
// kext, from the simulated chip (tests/) or from a program that holds a real chip through Linux's vfio.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

struct G9Mem {                          // DMA memory, zeroed, write-back cached on the CPU
	void *cpu;                          // contiguous here
	uint64_t *bus;                      // address of each 4 KB page as the chip sees it
	uint32_t pages;
	void *handle;                       // the supplier's
};

struct G9Ops {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);            // the register part of BAR 0
	void (*wr)(void *ctx, uint32_t reg, uint32_t v);
	uint64_t (*rdPte)(void *ctx, uint32_t entry);       // an entry of the global table, all 64 bits at once
	void (*wrPte)(void *ctx, uint32_t entry, uint64_t v);
	uint64_t (*now)(void *ctx);                         // ns, never goes back
	void (*delay)(void *ctx, uint32_t us);
	void (*barrier)(void *ctx);                         // everything written to memory so far is visible to the chip before what follows
	void (*flush)(void *ctx, const void *p, size_t n);  // CPU cache lines written back and dropped
	bool (*alloc)(void *ctx, uint32_t pages, G9Mem *out);
	void (*free)(void *ctx, G9Mem *m);
	void *(*heap)(void *ctx, size_t n);                 // ordinary memory, zeroed; nullptr: none left
	void (*unheap)(void *ctx, void *p, size_t n);
	void (*log)(void *ctx, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

struct G9Chip { uint16_t device; uint8_t family, gt; const char *name; };
enum { G9_SKL = 1, G9_KBL, G9_CFL, G9_CML };
const G9Chip *g9Probe(uint16_t device);                 // nullptr: not in our table, hands off

struct G9Config {
	uint16_t device;
	uint8_t revision;                   // PCI revision
	uint32_t entries;                   // size of the global table, from the PCI config word the manual names (g9Entries)
	uint32_t border;                    // entries below this are the display's: never written
	bool keepCacheTables = false;       // leave the cacheability tables (MOCS) as reset left them. For measuring only; false: set them
};
uint32_t g9Entries(uint16_t ggc);                       // 0: no global table

enum { G9_OK = 0, G9_EINVAL = -1, G9_ENOMEM = -2, G9_EAGAIN = -3, G9_EDEAD = -4, G9_ELOST = -5 };
enum { G9_MAP_READONLY = 1, G9_MAP_UNCACHED = 2 };
enum { G9_CLIENTS = 127, G9_JOB_BATCHES = 16, G9_IDLE_ROOM = 514 };

struct G9;                              // the core, opaque
struct G9Client;                        // opaque
struct G9Batch { uint64_t va; uint32_t bytes; };        // 8 byte aligned; ends itself
struct G9Stats { uint64_t jobs, switches, hangs, resets, tlbs, statusEntries; };
struct G9Info {
	uint32_t sliceMask, subsliceMask, eus;              // as the fuses say; subslices are the same in every slice; eus: enabled ones in all
	uint64_t timestampHz;                               // of the render engine's timestamp; 0: not known
	uint64_t timestamp;                                 // that timestamp now; 0 while asleep or lost
};

G9 *g9Start(const G9Ops *ops, const G9Config *cfg, int *err);   // nullptr: err says why, and the chip is as good as untouched
// Engine off, our global entries cleared, all memory given back; h is gone. If the chip doesn't answer: G9_ELOST, the memory it might still
// use is never given back (a log line says how much)
int g9Stop(G9 *h);
void g9Pump(G9 *h);                                     // reads status, retires jobs, finds hangs, starts what comes next. From a timer or an interrupt
bool g9Idle(const G9 *h);
bool g9Lost(const G9 *h);
void g9SetLimit(G9 *h, uint64_t ns);                    // how long one job may run. 2 s unless set
void g9GetStats(const G9 *h, G9Stats *out);
void g9GetInfo(G9 *h, G9Info *out);                     // reads registers: under the lock like the rest

G9Client *g9Open(G9 *h, int *err);
void g9Leave(G9 *h, G9Client *c);                       // takes nothing more; waiting jobs never run; what runs is ended after 200 ms. Returns at once
int g9TryClose(G9 *h, G9Client *c);                     // leaves, and once nothing of it runs gives everything back: G9_OK. Else G9_EAGAIN
int g9Map(G9 *h, G9Client *c, uint64_t va, const uint64_t *bus, uint64_t pages, uint32_t flags);     // all or nothing; never over a mapped page
// Unmaps when every job sent so far has ended. G9_OK: the chip can't reach the pages any more, they may be given back. G9_EAGAIN: ask again
// (the caller sends no jobs of c meanwhile). G9_ELOST: never give them back
int g9TryUnmap(G9 *h, G9Client *c, uint64_t va, uint64_t pages);
uint32_t g9Room(const G9Client *c);                     // so many batches surely fit into further g9Submit calls. Idle: at least G9_IDLE_ROOM
int g9Submit(G9 *h, G9Client *c, const G9Batch *b, uint32_t n, uint64_t *seq);      // 1 to G9_JOB_BATCHES. seq: 1, 2, 3 ... for each client
uint64_t g9Ended(const G9Client *c);                    // the last job that no longer runs, finished or not
uint64_t g9Finished(const G9Client *c);                 // the last job that the chip finished
bool g9Dead(const G9Client *c);                         // it hung the engine: nothing more is taken from it

bool g9Sleep(G9 *h);                                    // before the PC sleeps. Lets what runs end, a second at most. False: lost
bool g9Wake(G9 *h);                                     // after it: registers and global table are gone, memory isn't
