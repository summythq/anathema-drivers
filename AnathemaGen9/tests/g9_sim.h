// A strict model of the Gen9 render engine behind G9Ops, with simulated time. Where a real chip is only unreliable, this one records a
// violation. Sources: "skl06 p.20" = volume and PDF page in gen9-manuals, "F.L4" = notes/FACTS.md entry, "H.7" = notes/HARDWARE.md
// section. ASSUMED marks a rule the notes don't settle; notes/MODEL-QUESTIONS.md lists them. Written without sight of the driver.
// SPDX-License-Identifier: MIT
#pragma once
#include "../g9.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace g9sim {

constexpr uint32_t PAGE = 4096;
// H.3/H.4: registers the model itself needs by name
enum : uint32_t {
	R_EXCC = 0x2028, R_TAIL = 0x2030, R_HEAD = 0x2034, R_START = 0x2038, R_CTL = 0x203c, R_ACTHD = 0x2074, R_HWS_PGA = 0x2080,
	R_NOPID = 0x2094, R_HWSTAM = 0x2098, R_MI_MODE = 0x209c, R_IMR = 0x20a8, R_EIR = 0x20b0, R_EMR = 0x20b4, R_ESR = 0x20b8,
	R_INSTPM = 0x20c0, R_PWR = 0x20c8, R_RESET_CTRL = 0x20d0, R_BB_PER_CTX = 0x21c0, R_INDIRECT = 0x21c4, R_INDIRECT_OFF = 0x21c8,
	R_ELSP = 0x2230, R_ELSTAT = 0x2234, R_CTXCTL = 0x2244, R_GFX_MODE = 0x229c, R_CSB = 0x2370, R_CSB_PTR = 0x23a0,
	R_CTX_TS = 0x23a8, R_NONPRIV = 0x24d0, R_GPR = 0x2600, R_TIMESTAMP = 0x2358, R_FAULT = 0x4094, R_TLBCR = 0x4260,
	R_GDRST = 0x941c, R_FW_GT = 0xa188, R_FW_MEDIA = 0xa270, R_FW_RENDER = 0xa278, R_L3SQC4 = 0xb118, R_ACK_RENDER = 0x0d84,
	R_ACK_MEDIA = 0x0d88, R_ACK_GT = 0x130044, R_GFX_FLSH = 0x101008,
};
enum { D_RENDER = 1, D_MEDIA = 2, D_GT = 4 };
constexpr uint32_t IMAGE_PAGES = 22;    // skl07 p.72: the layout ends at DW 5150h behind the status page (F.L2: 22; skl06 p.21 says 20)

struct Config {
	uint16_t device = 0x1912;
	uint8_t revision = 7;
	uint16_t ggc = 1 << 6;              // 2 MB of global table
	uint32_t border = 2048;             // the display's entries
	bool keepCacheTables = false;       // SPEC D14: the core is told to leave the MOCS tables alone
	uint8_t clock = G9_CLOCK_WORK;      // SPEC D16
	bool ringClock = false;             // SPEC D17
	bool interrupts = false;            // SPEC D19
	uint32_t rpCaps = 0x00070917;       // 145998h (F.L20), 50 MHz units: highest 23, efficient 9, lowest 7: 1150, 450, 350 MHz. A GUESS
	int mailbox = 0;                    // 0 answers, 1 always busy, 2 answers with an error, 3 never answers
	uint8_t mbEfficient = 10;           // its reply to command 1Ah
	uint8_t slices = 1;                 // 9120h 27:25, enable
	uint8_t subslicesOff = 8;           // 9120h 23:20, disable
	uint8_t euOff[3] = { 0, 0, 0 };     // per slice, replicated to its subslices
	uint32_t euFuse[3] = { 0, 0, 0 };   // the whole register where the subslices differ (used when not 0)
	uint32_t ctcMode = 0x4, tsDivide = 0;   // A26Ch and 44074h (F.L17): crystal source, shift 2: 12 MHz. For the measured chip a GUESS: 3e92 didn't print them
};

struct Page {
	uint8_t *host = nullptr;
	bool alive = false, driver = false, released = false, structure = false;
	uint32_t gttRefs = 0;
	uint8_t lastType = 0xff;            // memory type of the last PPGTT access (0 UC .. 3 WB)
};

struct Buf { uint32_t *cpu; uint64_t bus; };   // one page of a client's memory

class Chip {
public:
	Config cfg;
	G9Ops ops{};
	std::vector<std::string> violations;
	std::map<std::string, uint64_t> counts;
	std::string lastLog;
	bool verbose = false;
	// ways of not answering
	bool allOnes = false, neverReady = false, resetStuck = false;
	// allowed behaviour a real chip might show, off unless a run asks for it
	bool tlbRegOnly = false;            // only 4260h drops translations and walk cache entries, and it takes long
	bool slowSave = false;              // a context's image and status are written long after its last command
	uint32_t notSaved = 0;              // a broken chip: this register is not part of a context
	uint64_t timestampBase = 0;         // added to the timestamp, which has 36 bits (skl02c-mz p.763)
	uint64_t countsAt = 0;              // a chip whose counter disagrees with its clock registers (0: it agrees)
	uint64_t timestampHz() const {      // F.L17; 0: the registers read all ones, nothing can be said
		if (cfg.ctcMode == 0xffffffff || ((cfg.ctcMode & 1) && cfg.tsDivide == 0xffffffff)) return 0;
		if (cfg.ctcMode & 1) return (uint64_t)((cfg.tsDivide & 0x3ff) + 1) * 1000000 + 1000000 / ((cfg.tsDivide >> 12 & 0xf) + 1);
		return 24000000u >> (3 - (cfg.ctcMode >> 1 & 3));
	}
	uint64_t counterHz() const { return countsAt ? countsAt : timestampHz() ? timestampHz() : 12000000; }
	uint64_t timestamp() const { return (t * (counterHz() / 1000) / 1000000 + timestampBase) & 0xfffffffffull; }
	uint32_t fuse(uint32_t r) const {   // skl02c-mz p.423-428
		bool report = measured && cfg.device == 0x3e92;
		if (r == 0x9120) return report ? 0x2288d144 : (uint32_t)cfg.slices << 25 | (uint32_t)cfg.subslicesOff << 20;
		uint32_t s = (r - 0x9134) / 4;
		if (report) return s ? 0 : 0x00800000;
		return cfg.euFuse[s] ? cfg.euFuse[s] : cfg.euOff[s] * 0x01010101u;
	}
	uint64_t lastClientRoot = 0;        // the PML4 the last client batch ran with
	// What one Coffee Lake GT2 (8086:3e92 revision 0) did: notes/REPORT-3e92-2026-12-25.txt, "3e92" below. One chip, so the
	// other kinds stay stricter. What it didn't show is left as in the usual chip
	bool measured = false;
	void asMeasured() {
		measured = true;
		measuredDefaults();
	}
	// allocation
	uint64_t allocCalls = 0, failAt = UINT64_MAX, failed = 0;
	uint64_t regReads = 0, regWrites = 0, pteWrites = 0;
	// what the registers held when the last client batch started, for checking workarounds
	std::map<uint32_t, uint32_t> atBatch;

	explicit Chip(const Config &c = Config()) : cfg(c) {
		ops = { this, sRd, sWr, sRdPte, sWrPte, sNow, sDelay, sBarrier, sFlush, sAlloc, sFree, sHeap, sUnheap, sLog };
		entries = (uint32_t)((cfg.ggc >> 6 & 3) ? (1u << ((cfg.ggc >> 6 & 3))) : 0) * 131072;  // H.5: 2, 4, 8 MB of 8 byte entries
		ggtt.assign(entries, 0);
		for (uint32_t i = 0; i < cfg.border && i < entries; i++)
			ggtt[i] = 0x7000000000ull + (uint64_t)i * PAGE + 1;      // the firmware's picture
		display = ggtt;
		verbose = getenv("G9_SIM_LOG") != nullptr;
		regs[R_L3SQC4] = 0x40400000;                                // skl02c-al p.1118
		tableDefaults();
		speedDefaults();
	}
	~Chip() {
		for (auto &a : allocs) { ::free(a.second.cpu); ::free(a.second.bus); }
		for (auto &b : bufs) ::free(b);
		for (auto &h : heap) ::free(h.first);
	}
	Chip(const Chip &) = delete;

	G9Config g9cfg() const { return { cfg.device, cfg.revision, entries, cfg.border, cfg.keepCacheTables, cfg.clock, cfg.ringClock, cfg.interrupts }; }
	// ---- interrupts (H.18; skl12 p.153-154, skl02c-al p.943-944, skl02c-mz p.35-37)
	// Open in the manuals, so both ways are run: does IMR 20A8h gate the CPU path in series with 44304h; does a render reset clear the
	// render halves of 44304h-4430Ch ("reset: soft")
	bool irqSeries = true, irqResetClears = true;
	uint32_t irqImr = IMR_OFF, irqIer = IER_OTHER, irqIir = IIR_OTHER, irqQueued = 0;
	uint32_t deImr = 0xffffffff, deIer = 0, deIir = 0;      // display pipe A (44400h-4440Ch): another driver's
	bool master = false;                // 44200h bit 31: the owner of the line sets it
	// what goes wrong on purpose
	bool loseEdges = false;             // messages that never arrive
	bool storm = false;                 // the event is there again the moment it is cleared
	bool slowAck = false;               // half a millisecond passes after every register access of the handler
	bool slowIrqRegs = false;           // the same after every access to the interrupt registers, the pump's too
	uint64_t lateNs = 0;                // how long a message takes to reach the handler
	uint32_t stuckIir = 0;              // bits that don't clear
	uint64_t edges = 0, handled = 0;    // messages the chip sent, and how often the handler ran
	std::function<void()> onEdge;       // the owner's handler
	// the other owners' bits: the blitter's halves and one of its errors pending but not enabled
	static constexpr uint32_t IMR_OFF = 0xfffeffff, IER_OTHER = 0x00010000, IIR_OTHER = 0x00080000;
	void setMaster(bool on) { master = on; line(); }
	// as firmware or an earlier owner may leave the render engine's halves
	void leaveInterrupts() { irqImr = 0xfffe0000; irqIer = IER_OTHER | 0x1111; irqIir = IIR_OTHER | 0x0111; }
	void displayEvent() { deIir |= 1; line(); }
	// an interrupt event of the render engine, bits of skl02c-al p.944
	void event(uint32_t bits) {
		uint32_t mask = irqImr | (irqSeries ? reg(R_IMR) : 0);     // skl02c-al p.1095: masked bits aren't reported in the IIR
		bits &= ~mask;
		if (!bits) return;
		irqQueued |= bits & irqIir;                    // skl12 p.153: a second one is held back
		irqIir |= bits;
		line();
	}
	// ---- the render clock (F.L19, L20), in steps of 50/3 MHz
	uint32_t lowStep() const { return (cfg.rpCaps >> 16 & 0xff) * 3; }
	uint32_t highStep() const { return (cfg.rpCaps & 0xff) * 3; }
	bool limitsMakeSense() const { return highStep() > lowStep(); }
	uint32_t requested() const { return reg(0xa008) >> 23; }
	uint32_t running_step() const { return runStep ? runStep : lowStep(); }     // ASSUMED: unasked, the lowest
	uint64_t clockWrites = 0, mailboxTouches = 0;
	uint32_t askedAtBatch = 0;          // what was asked for when the last client batch started
	uint32_t diesAtStep = 0;            // a broken chip: the engine stops for good once it runs this fast
	std::set<uint32_t> ringSet;         // GPU ratios the ring clock table was written for, since power came
	uint32_t stuckReg = 0;              // a broken chip: this register reads 0 whatever was written
	// the two cache tables as a reset leaves them: L3 by skl05 p.155-156; for the other no default is given (ASSUMED)
	static uint32_t l3Default(uint32_t n) {
		static const uint8_t e[16] = { 0x00, 0x10, 0x13, 0x17, 0x1f, 0x20, 0x13, 0x17, 0x1f, 0x30, 0x13, 0x17, 0x1f, 0, 0, 0 };
		return e[n % 16];
	}
	uint32_t llcDefault(uint32_t n) const {
		if (measured) {                             // 3e92: entries 0-3, 62 and 63 as found
			if (n < 4) { static const uint8_t f[4] = { 0x30, 0x34, 0x38, 0x31 }; return f[n]; }
			if (n == 62) return 0x37;
			if (n == 63) return 0x3b;
		}
		return 0x3b | (n & 7) << 8;
	}
	static bool isTableReg(uint32_t r) { return (r >= 0xc800 && r <= 0xc8fc) || (r >= 0xb020 && r <= 0xb09c); }
	uint64_t time() const { return t; }
	// Start of one call into the core: a wait without limit shows as simulated time running away inside it
	void call() { callStart = t; callOps = 0; }
	// Time passing while nobody talks to the chip
	void idle(uint32_t us) { t += (uint64_t)us * 1000; run(); call(); deliver(); call(); }

	void violate(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
		char s[256];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(s, sizeof s, fmt, ap);
		va_end(ap);
		if (verbose) fprintf(stderr, "sim %llu ns: VIOLATION %s\n", (unsigned long long)t, s);
		if (violations.size() < 40 && std::find(violations.begin(), violations.end(), s) == violations.end()) violations.push_back(s);
	}
	uint64_t count(const char *k) const { auto i = counts.find(k); return i == counts.end() ? 0 : i->second; }

	// ---- the test's side ----
	Buf page() {
		uint8_t *p = (uint8_t *)aligned_alloc(PAGE, PAGE);
		memset(p, 0, PAGE);
		bufs.push_back(p);
		uint64_t bus = newBus();
		pages[bus] = Page{};
		pages[bus].host = p;
		pages[bus].alive = true;
		return { (uint32_t *)p, bus };
	}
	// The core said the chip can't reach this page any more: from now on any access is a violation (SPEC 4)
	void release(uint64_t bus) {
		for (auto &e : tlb)
			if (e.second.bus == bus) violate("released page %llx is still in the TLB (va %llx)", (unsigned long long)bus,
			                                 (unsigned long long)(e.first.second << 12));
		if (tlbRegOnly && tlbBusy) violate("released page while the TLB invalidation is still busy");
		for (uint64_t root : roots)
			if (alive(root) && tableReaches(root, 3, bus))
				violate("released page %llx is still in a client's page tables", (unsigned long long)bus);
		pages[bus].released = true;
	}
	uint8_t typeOf(uint64_t bus) { return pages[bus].lastType; }
	// every page a batch in that space could write, whoever mapped it
	std::vector<uint64_t> writable(uint64_t root) {
		std::vector<uint64_t> v;
		walk(root, 3, 0, v);
		return v;
	}
	// A chip as an earlier owner might leave it: odd status pointers, open FORCE_TO_NONPRIV slots, stopped rings, old bits
	void leaveOdd(uint32_t writePtr, uint32_t readPtr) {
		csbWrite = writePtr & 7;
		regs[R_CSB_PTR] = (readPtr & 7) << 8;
		for (uint32_t i = 0; i < 12; i++) regs[R_CSB + 4 * i] = 0xffffffffu >> i;
		junkSlots();
		regs[R_MI_MODE] = 0x100;
		regs[R_EIR] = 0x11;
		regs[R_FAULT] = 1;
		regs[R_INSTPM] = 0x20;
		regs[R_IMR] = 0;
		for (auto &d : fw) d.req = d.ack = 1;
	}
	size_t liveDma() const { return allocs.size(); }
	size_t liveHeap() const { return heap.size(); }
	bool engineIdle() const { return !running && !pending; }
	bool displayIntact() const { return std::equal(display.begin(), display.begin() + std::min<size_t>(cfg.border, entries), ggtt.begin()); }
	uint64_t pte(uint32_t i) const { return ggtt[i]; }
	void setFaultOk(bool b) { quietFaults = b; }

	// The PC's sleep: registers, global table, TLB and engine state are gone, system memory stays
	void powerLoss() {
		if (running) violate("power went away while a context was running");
		regs.clear();
		regs[R_L3SQC4] = 0x40400000;
		tableDefaults();
		speedDefaults();
		runStep = 0;
		clockAt = mbDone = 0;
		mbCommand = 0;
		ringSet.clear();
		if (measured) measuredDefaults();               // ASSUMED: power brings the same values as a reset
		for (auto &d : fw) d = Fw{};
		junkSlots();                                    // ASSUMED: firmware may leave anything in them
		for (uint32_t i = cfg.border; i < entries; i++) setPte(i, 0);
		irqImr = IMR_OFF;                               // skl12 p.153: a warm reset resets all interrupt logic
		irqIer = IER_OTHER;
		irqIir = IIR_OTHER;
		irqQueued = deIer = deIir = 0;
		master = lineUp = edgePending = false;
		clearEngine();
		tlb.clear();
		walkCache.clear();
		resetPending = tlbBusy = repeatAllowed = false;
		csbWrite = 2;
		needInval = needRo = false;
	}

private:
	struct Fw { uint16_t req = 0, ack = 0; uint64_t at = 0; };
	struct Alloc { void *cpu; uint64_t *bus; uint32_t pages; };
	struct Tlb { uint64_t bus; bool rw; uint8_t type; };
	struct Desc { bool valid = false; uint64_t raw = 0; uint32_t lrca = 0, id = 0; };
	struct Ring { uint32_t start = 0, head = 0, tail = 0, ctl = 0; uint64_t root = 0; uint32_t size() const { return ((ctl >> 12 & 0x1ff) + 1) * PAGE; } };
	enum Src { RING, BATCH_PPGTT, BATCH_GGTT, INDIRECT };

	uint64_t t = 1000, engineAt = 0, callStart = 0, callOps = 0;
	uint32_t entries = 0;
	std::vector<uint64_t> ggtt, display;
	std::unordered_map<uint64_t, Page> pages;
	std::map<void *, Alloc> allocs;
	std::vector<void *> bufs;
	std::map<void *, size_t> heap;
	std::unordered_map<uint32_t, uint32_t> regs;
	uint64_t busNext = 0x123456000ull;
	Fw fw[3];                           // render, media, GT
	// execlists
	bool running = false, pending = false;
	Desc cur[2], next[2], resident;
	int active = 0;
	uint64_t pendingAt = 0, barriers = 0, barriersAtSubmit = 0;
	uint32_t port[4], portN = 0;
	uint32_t ccid = 0, csbWrite = 2, lastReason = 0;
	std::set<uint32_t> preempted;
	struct Left { uint32_t head; uint64_t pc; bool ggtt; };
	std::map<uint32_t, Left> inside;    // contexts that were switched out in the middle of a batch
	uint32_t flushed = 0;               // write caches flushed with a CS stall since the last client batch
	// the loaded context
	Ring ring;
	std::unordered_map<uint32_t, uint32_t> ringSeen;            // ring contents as they were when the tail was read
	bool inBatch = false, batchGgtt = false, waiting = false, spinning = false, stuck = false, arbOn = true, dirty = false;
	uint64_t pc = 0;
	bool needInval = false, needRo = false, needRoCtx = false, executedSinceReset = false, quietFaults = true;
	bool resetPending = false, tlbBusy = false;
	bool repeatAllowed = false;         // a reset was properly asked for: the one repeat of F.L6 step 8 may follow
	uint64_t resetAt = 0, tlbAt = 0, readyAt = 0, idleAt = 0;
	std::map<std::pair<uint64_t, uint64_t>, Tlb> tlb;      // by (tag, va page); the tag is 0 unless tlbRegOnly
	std::set<uint64_t> walkCache, roots;
	std::vector<std::pair<uint64_t, uint64_t>> dropTlb;    // what a 4260h under way will drop
	std::vector<uint64_t> dropWalk;
	// a context on its way out (slowSave)
	bool switching = false, saved = false;
	uint32_t switchWhy = 0;
	uint64_t switchAt = 0;
	std::vector<uint32_t> switchImage;
	std::vector<uint64_t> switchPages, switchRing;
	std::map<uint32_t, std::vector<uint32_t>> images;      // by context address: the image as the engine last saved it

	// what reset and power leave in registers the core reads or changes for speed (H.17.7, F.L23); 9424h bit 0 ASSUMED set
	void speedDefaults() {
		regs[R_IMR] = 0xffffffff;                       // skl02c-al p.1095
		regs[0x4a30] = 0x0200fe00;
		regs[0x9008] = 0x181;
		regs[0xb100] = 0x00810000;
		regs[0xb004] = 0x29124100;
		regs[0x9424] = 1;
	}
	void clockRun() {
		uint32_t want = reg(0xa024) == 0xd92 && limitsMakeSense() && requested() ? requested() : lowStep();    // F.L19: the mode
		if (want == running_step()) { clockAt = 0; return; }
		if (!clockAt) clockAt = t + 300000;             // the power controller takes its time
		else if (t >= clockAt) { runStep = want; clockAt = 0; }
	}
	// every command costs time by the clock: 100 ns at the highest
	uint64_t cost() const { return limitsMakeSense() ? 100ull * highStep() / running_step() : 100; }
	// ---- the power controller's mailbox (F.L20, L21)
	void mailboxTouch() {
		mailboxTouches++;
		if (!cfg.ringClock) violate("the power controller's mailbox touched although no ring clock was asked for");
		if (!mbFirst) mbFirst = t;
		if ((cfg.mailbox == 1 || cfg.mailbox == 3) && t > mbFirst + 60000000)
			violate("mailbox touched again long after it did not answer");     // SPEC D17
	}
	uint32_t mailboxRead(uint32_t r) {
		mailboxTouch();
		if (r == 0x138128) return mbData;
		if (r == 0x13812c) return mbData1;
		if (cfg.mailbox == 1 || (cfg.mailbox == 3 && mbCommand)) return 0x80000000u | mbCommand;
		if (t < mbDone) return 0x80000000u | mbCommand;
		if (mbStatus) mbFailed = true;
		return mbStatus;
	}
	void mailboxWrite(uint32_t r, uint32_t v) {
		mailboxTouch();
		bool busy = cfg.mailbox == 1 || (cfg.mailbox == 3 && mbCommand) || t < mbDone;
		if (busy) { violate("mailbox written while busy"); return; }
		if (mbFailed) violate("mailbox used again after it answered with an error");
		if (r == 0x138128) { mbData = v; return; }
		if (r == 0x13812c) { mbData1 = v; return; }
		if (!(v & 0x80000000u)) { violate("mailbox command without the busy bit"); return; }
		if (mbData1) violate("mailbox second data word not 0");
		mbCommand = v & 0x7fffffff;
		mbDone = t + 30000;
		mbStatus = cfg.mailbox == 2 ? 1 : 0;
		if (cfg.mailbox) return;
		if (mbCommand == 0x1a) mbData = (uint32_t)cfg.mbEfficient << 8;
		else if (mbCommand == 0x08) {
			uint32_t g = mbData & 0xff;
			if ((mbData >> 16 & 0xff) != g || (mbData & 0xff00ff00u)) violate("ring clock entry %08x isn't twice the GPU ratio", mbData);
			if (g * 3 < lowStep() || g * 3 > highStep()) violate("ring clock entry for ratio %u, outside the limits", g);
			ringSet.insert(g);
		} else
			violate("mailbox command %x which the notes don't have", mbCommand);
	}
	void tableDefaults() {
		for (uint32_t n = 0; n < 64; n++) regs[0xc800 + 4 * n] = llcDefault(n);
		for (uint32_t n = 0; n < 32; n++) regs[0xb020 + 4 * n] = l3Default(2 * n) | l3Default(2 * n + 1) << 16;
	}
	// a write to a table register by the core. skl05 p.154, p.156: entry 63, and 62 of the LLC table, are the hardware's
	void tableWrite(uint32_t r, uint32_t v) {
		if (!isTableReg(r)) return;
		if (cfg.keepCacheTables) violate("cache table register %x written although the tables are to be left alone", r);
		if (r == 0xc8f8 || r == 0xc8fc) violate("write to a cache table entry reserved for the hardware (%x)", r);
		if (r == 0xb09c && v >> 16 != l3Default(63)) violate("write changes the L3 table entry reserved for the hardware (63)");
	}
	// SPEC D14, at a client's batch: entry 0 uncached, 1 the page table's choice for the LLC, 2 write back, every other like 0
	void checkTables() {
		auto llc = [&](uint32_t n) { return reg(0xc800 + 4 * n); };
		auto l3 = [&](uint32_t n) { return reg(0xb020 + 4 * (n / 2)) >> 16 * (n & 1) & 0xffff; };
		// skl05 p.156-158: 1:0 cacheability (0 page table, 1 uncached, 3 write back), 3:2 target (2, 3 LLC and eLLC), 5:4 age (3 longest)
		uint32_t a = llc(0), b = llc(1), c = llc(2);
		if ((a & 3) != 1 || (a & ~0x3fu)) violate("cache table: LLC entry 0 is not uncached (%x)", a);
		if ((b & 3) != 0 || (b & 0x38) != 0x38 || (b & ~0x3fu)) violate("cache table: LLC entry 1 (%x)", b);
		if ((c & 3) != 3 || (c & 0x38) != 0x38 || (c & ~0x3fu)) violate("cache table: LLC entry 2 (%x)", c);
		// skl05 p.154-155: 5:4 L3 (1 uncached, 3 write back), 3:0 skip caching, which F.L15 forbids
		if ((l3(0) & ~0x30u) || (l3(0) >> 4 & 3) != 1) violate("cache table: L3 entry 0 is not uncached without skip caching (%x)", l3(0));
		if (l3(1) != 0x30 || l3(2) != 0x30) violate("cache table: L3 entries 1 and 2 are not write back without skip caching (%x %x)", l3(1), l3(2));
		for (uint32_t n = 3; n < 62; n++)
			if (llc(n) != a) violate("cache table: LLC entry %u is not like entry 0 (%x)", n, llc(n));
		for (uint32_t n = 3; n < 63; n++)
			if (l3(n) != l3(0)) violate("cache table: L3 entry %u is not like entry 0 (%x)", n, l3(n));
		if (llc(62) != llcDefault(62) || llc(63) != llcDefault(63) || l3(63) != l3Default(63))
			violate("cache table: an entry reserved for the hardware was changed");
	}
	void junkSlots() {
		static const uint32_t junk[] = { R_GDRST, R_HWS_PGA, R_GFX_MODE, R_RESET_CTRL, R_ELSP, R_FAULT, 0x4260, 0x40e0, 0x9400, 0x7300, 0x20e0, R_NONPRIV };
		for (uint32_t i = 0; i < 12; i++) regs[R_NONPRIV + 4 * i] = junk[i];
	}
	void walk(uint64_t table, int level, uint64_t va, std::vector<uint64_t> &out) {
		auto i = pages.find(table);
		if (i == pages.end() || !i->second.alive) return;
		const uint64_t *e = (const uint64_t *)i->second.host;
		for (uint64_t k = 0; k < 512 && out.size() < 4096; k++) {
			if (!(e[k] & 1)) continue;
			uint64_t at = va | k << (12 + 9 * level);
			if (level) walk(e[k] & 0x7ffffff000ull, level - 1, at, out);
			else if (e[k] & 2) out.push_back(at);
		}
	}
	// the parts of an image that a skipped restore would not read again. Not Context Control, tail and timestamp
	std::vector<uint32_t> imageWords(uint32_t lrca) {
		std::vector<uint32_t> v;
		auto add = [&](uint32_t dw) { uint32_t *p = image(lrca, dw); v.push_back(p ? *p : 0); };
		for (uint32_t dw : { 5u, 9u, 11u, 0x19u, 0x1bu, 0x1du, 0x31u, 0x33u, 0x43u }) add(dw);
		for (auto &s : slots()) add(s.second + 1);
		return v;
	}

	uint32_t reg(uint32_t r) const { auto i = regs.find(r); return i == regs.end() ? 0 : i->second; }
	uint64_t newBus() { busNext += PAGE * (1 + (busNext >> 12) % 3); return busNext; }   // never contiguous for long, above 4 GB
	bool alive(uint64_t bus) const { auto i = pages.find(bus); return i != pages.end() && i->second.alive; }

	// ---- memory as the chip reaches it ----
	uint8_t *chipPage(uint64_t bus, const char *who) {
		auto i = pages.find(bus & ~(uint64_t)(PAGE - 1));
		if (i == pages.end() || !i->second.alive) { violate("chip reaches memory that isn't there or was given back (%s, %llx)", who, (unsigned long long)bus); return nullptr; }
		if (i->second.released) { violate("chip reaches a released page (%s, %llx)", who, (unsigned long long)bus); return nullptr; }
		return i->second.host;
	}
	uint32_t *ggttPtr(uint32_t addr, const char *who, bool structure = true) {
		uint32_t i = addr / PAGE;
		if (i >= entries || !(ggtt[i] & 1)) { violate("chip reaches an unmapped global address %08x (%s)", addr, who); return nullptr; }
		if (i < cfg.border) { violate("engine reaches the display's part of the global table (%s, %08x)", who, addr); return nullptr; }
		uint64_t bus = ggtt[i] & 0x7ffffff000ull;                   // skl05 p.89: bits 38:12
		uint8_t *p = chipPage(bus, who);
		if (!p) return nullptr;
		if (structure) pages[bus].structure = true;
		return (uint32_t *)(p + (addr & (PAGE - 1) & ~3u));
	}
	bool tableReaches(uint64_t table, int level, uint64_t bus) {
		auto i = pages.find(table);
		if (i == pages.end() || !i->second.alive) return false;
		const uint64_t *e = (const uint64_t *)i->second.host;
		for (int k = 0; k < 512; k++) {
			if (!(e[k] & 1)) continue;
			uint64_t a = e[k] & 0x7ffffff000ull;
			if (level ? tableReaches(a, level - 1, bus) : a == bus) return true;
		}
		return false;
	}
	bool isTableOf(uint64_t table, int level, uint64_t bus) {
		if (table == bus) return true;
		auto i = pages.find(table);
		if (!level || i == pages.end() || !i->second.alive) return false;
		const uint64_t *e = (const uint64_t *)i->second.host;
		for (int k = 0; k < 512; k++)
			if ((e[k] & 1) && isTableOf(e[k] & 0x7ffffff000ull, level - 1, bus)) return true;
		return false;
	}
	// a context reload or PIPE_CONTROL
	void invalidate() {
		counts["tlb-invalidate"]++;
		if (tlbRegOnly) return;
		tlb.clear();
		walkCache.clear();
	}

	// skl05 p.103-110: four levels, PDP0 is the PML4 (skl02d p.132). nullptr: fault
	uint32_t *ppgtt(uint64_t va, bool write) {
		uint64_t vp = va >> 12 & 0xfffffffffull;
		std::pair<uint64_t, uint64_t> key(tlbRegOnly ? ring.root : 0, vp);
		auto hit = tlb.find(key);
		if (hit == tlb.end()) {
			uint64_t table = ring.root;
			Tlb e{ 0, false, 0 };
			for (int level = 3; level >= 0; level--) {
				uint64_t *p = (uint64_t *)chipPage(table, "page walk");
				if (!p) return nullptr;
				pages[table].structure = true;
				walkCache.insert(table);
				uint64_t v = p[vp >> (9 * level) & 511];
				if (!(v & 1)) return nullptr;
				if (level && (v & 0x80)) violate("large page bit set in a paging entry: %llx", (unsigned long long)v);
				if (v >> 39) violate("paging entry has address bits above 38: %llx", (unsigned long long)v);
				table = v & 0x7ffffff000ull;
				if (!level) {
					if (v & 0x200) violate("null page bit set in a PTE");
					uint32_t idx = (v >> 7 & 1) * 4 + (v >> 4 & 1) * 2 + (v >> 3 & 1);      // F.L10
					uint32_t pat = reg(idx < 4 ? 0x40e0 : 0x40e4) >> (8 * (idx & 3));
					e = { table, (v & 2) != 0, (uint8_t)(pat & 3) };
				}
			}
			hit = tlb.emplace(key, e).first;
		} else
			counts["tlb-hit"]++;
		const Tlb &e = hit->second;
		if (write && !e.rw) {                           // skl05 p.151; F.L10 differs, and 3e92 dropped it without a fault
			counts["write-to-read-only"]++;
			return measured ? &dropped : nullptr;
		}
		uint8_t *p = chipPage(e.bus, "client access");
		if (!p) return nullptr;
		if (pages[e.bus].structure) violate("a client address space reaches a page the engine uses as its own structure (va %llx)", (unsigned long long)va);
		pages[e.bus].lastType = e.type;
		return (uint32_t *)(p + (va & (PAGE - 1) & ~3ull));
	}

	// skl05 p.151: any fault hangs the engine until a reset
	void fault(uint64_t va, const char *why, Src src) {
		stuck = true;
		counts["fault"]++;
		event(1u << 7);
		regs[R_FAULT] = 1;
		regs[R_EIR] |= 0x10;
		if (src == RING || src == INDIRECT || !quietFaults) violate("page fault in the core's own commands (%s, %llx)", why, (unsigned long long)va);
	}

	// ---- context images ----
	// register, DW of its address in the register state (skl07 p.57-66; those skl07 doesn't list: where 3e92 had them)
	static const std::vector<std::pair<uint32_t, uint32_t>> &slots() {
		static const std::vector<std::pair<uint32_t, uint32_t>> s = [] {
			std::vector<std::pair<uint32_t, uint32_t>> v;
			auto range = [&v](uint32_t first, uint32_t last, uint32_t dw) { for (uint32_t r = first; r <= last; r += 4, dw += 2) v.push_back({ r, dw }); };
			range(R_EXCC, R_EXCC, 0x52); range(R_MI_MODE, R_MI_MODE, 0x54); range(R_INSTPM, R_INSTPM, 0x56);
			range(0x2158, 0x2158, 0x64); range(0x241c, 0x241c, 0x66); range(R_GPR, R_GPR + 0x7c, 0x68);
			range(0x2300, 0x2344, 0xb6); range(0x2500, 0x2508, 0xe4); range(0x2400, 0x2418, 0xea); range(0x2420, 0x2440, 0xf8);
			range(0xc800, 0xc8fc, 0x182); range(0x7034, 0x7034, 0x212); range(0xb020, 0xb09c, 0x216); range(0x7000, 0x7008, 0x38e);
			range(0x7028, 0x7028, 0x39c); range(0xe400, 0xe404, 0x3b2); range(0x7014, 0x7014, 0x396); range(0x7300, 0x7304, 0x39e);     // 3e92
			range(0x2580, 0x2580, 0xe2); range(0xe100, 0xe100, 0x432); range(0xe180, 0xe188, 0x434); range(0xe194, 0xe194, 0x43a);       // 3e92
			range(0xe4f0, 0xe4f0, 0x3c2);                                                                                              // 3e92
			range(0x5200, 0x528c, 0x660);
			return v;
		}();
		return s;
	}
	static bool masked(uint32_t r) {
		switch (r) {
		case R_MI_MODE: case R_INSTPM: case R_RESET_CTRL: case R_GFX_MODE: case R_CTXCTL: case 0x2050: case 0x2088: case 0x2090:
		case 0x20d4: case 0x20e0: case 0x20e4: case 0x2580: case 0x7000: case 0x7004: case 0x7008: case 0x7014: case 0x7300: case 0x7304:
		case 0xe100: case 0xe180: case 0xe184: case 0xe188: case 0xe194: case 0xe4f0: case R_FW_GT: case R_FW_MEDIA: case R_FW_RENDER:
			return true;
		}
		return false;
	}
	void setReg(uint32_t r, uint32_t v) {
		if (masked(r)) { uint32_t m = v >> 16; regs[r] = (reg(r) & ~m) | (v & m); }
		else regs[r] = v;
	}
	// DW n of the register state, which begins one page behind the context's address (skl06 p.23)
	uint32_t *image(uint32_t lrca, uint32_t dw) { return ggttPtr(lrca + PAGE + dw * 4, "context image"); }

	bool checkImageMapped(uint32_t lrca) {
		for (uint32_t i = 0; i < IMAGE_PAGES; i++)
			if (!ggttPtr(lrca + i * PAGE, "context image (22 pages)")) return false;
		return true;
	}
	// Where the ring tail is taken from the image (restore and lite restore)
	bool sampleTail() {
		uint32_t *p = image(resident.lrca, 7);
		if (!p) return false;
		uint32_t tail = *p, size = ring.size();
		if (tail & ~0x1ffff8u) violate("ring tail %x has reserved bits or isn't 8 byte aligned", tail);      // skl02c-mz p.782
		tail &= 0x1ffff8;
		if (tail >= size) { violate("ring tail %x beyond the ring of %x bytes", tail, size); return false; }
		uint32_t head = ring.head & 0x1ffffc;
		if (head / 64 == tail / 64 && head > tail) violate("ring head %x above tail %x in the same cache line", head, tail);   // F.L11
		ring.tail = tail;
		ringSeen.clear();
		for (uint32_t o = head; o != tail; o = (o + 4) % size) {
			uint32_t *d = ggttPtr(ring.start + o, "ring");
			if (!d) return false;
			ringSeen[o] = *d;
		}
		return true;
	}

	void restore(const Desc &d) {
		resident = d;
		running = true;
		inBatch = waiting = spinning = stuck = false;
		arbOn = true;
		if (!checkImageMapped(d.lrca)) { stuck = true; return; }
		uint32_t *head = image(d.lrca, 5), *start = image(d.lrca, 9), *ctl = image(d.lrca, 11);
		uint32_t *pu = image(d.lrca, 0x31), *pl = image(d.lrca, 0x33);
		uint64_t root = (uint64_t)*pu << 32 | *pl;
		if (ccid == d.lrca && !(d.raw & 4)) {          // skl02d p.132: the image isn't read again
			counts["restore-skipped"]++;
			if (images.count(d.lrca) && images[d.lrca] != imageWords(d.lrca))
				violate("context image changed, but without force restore the engine keeps what it has (CCID match)");
			sampleTail();
			resumeBatch(d.lrca, ring.head);
			return;
		}
		counts["restore"]++;
		if (preempted.count(d.lrca) && !(d.raw & 4)) counts["resume-preempted-without-force-restore"]++;    // H.16.4, WA 0523 (APL)
		bool resumed = preempted.erase(d.lrca) != 0;
		invalidate();                                   // skl05 p.147: the context reload acts as a TLB invalidation
		ccid = d.lrca;
		needRoCtx = !resumed;
		// ring context, skl07 p.57-58
		static const uint32_t fixed[][2] = { { 2, R_CTXCTL }, { 4, R_HEAD }, { 6, R_TAIL }, { 8, R_START }, { 10, R_CTL }, { 0x30, 0x2274 }, { 0x32, 0x2270 } };
		for (auto &f : fixed) {
			uint32_t *p = image(d.lrca, f[0]);
			if (*p != f[1]) violate("ring context DW %x names register %x, not %x", f[0], *p, f[1]);
		}
		static const uint32_t hdr[][2] = { { 1, 0x1b }, { 0x21, 0x11 }, { 0x41, 0x01 } };
		for (auto &h : hdr) {
			uint32_t v = *image(d.lrca, h[0]);
			if (v >> 23 != 0x22 || (v & 0xff) != h[1]) violate("ring context DW %x is not the load register header (%08x)", h[0], v);
			if (v & 0x1000) counts["lri-force-posted"]++;
		}
		ring.start = *start;
		ring.ctl = *ctl;
		ring.head = *head;
		ring.root = root;
		if (ring.start & 0xe0000fff) violate("ring start %08x: bits 31:29 and 11:0 must be zero", ring.start);     // skl02c-mz p.781
		if (!(ring.ctl & 1)) violate("ring control has the ring disabled");
		if (ring.ctl & 6) violate("automatic head report on with execlists");         // skl02c-mz p.776-778
		if (ring.ctl & 0xffe00ff8) violate("ring control has reserved bits: %08x", ring.ctl);
		if ((ring.head & 0x1ffffc) >= ring.size()) { violate("ring head beyond the ring"); stuck = true; return; }
		if ((root & (PAGE - 1)) || !alive(root)) { violate("PDP0 is not the address of a page table: %llx", (unsigned long long)root); stuck = true; return; }
		roots.insert(root);
		pages[root].structure = true;
		if (!sampleTail()) { stuck = true; return; }
		uint32_t cc = *image(d.lrca, 3);
		regs[R_CTXCTL] &= ~1u;                          // ASSUMED: inhibit comes only from the image of the context that is loaded
		setReg(R_CTXCTL, cc);
		for (uint32_t r : { R_BB_PER_CTX, R_INDIRECT, R_INDIRECT_OFF, R_PWR }) regs[r] = 0;
		static const uint32_t opt[][2] = { { 0x18, R_BB_PER_CTX }, { 0x1a, R_INDIRECT }, { 0x1c, R_INDIRECT_OFF }, { 0x42, R_PWR }, { 0x22, R_CTX_TS } };
		for (auto &o : opt) {
			uint32_t a = *image(d.lrca, o[0]);
			if (a == o[1]) regs[o[1]] = *image(d.lrca, o[0] + 1);
			else if (a) violate("ring context DW %x names register %x, not %x", o[0], a, o[1]);
		}
		checkPower(reg(R_PWR));
		if (reg(R_CTXCTL) & 1)
			counts["restore-inhibited"]++;              // skl06 p.23: the engine keeps what the previous context left
		else {
			if (*image(d.lrca, 0x68) != R_GPR)
				violate("restore not inhibited, but the image has no engine state the engine could have written");
			else
				for (auto &s : slots())
					if (s.first != notSaved && *image(d.lrca, s.second) == s.first) setReg(s.first, *image(d.lrca, s.second + 1));
		}
		preamble();
		resumeBatch(d.lrca, ring.head);
	}
	void resumeBatch(uint32_t lrca, uint32_t head) {
		auto i = inside.find(lrca);
		if (i == inside.end()) return;
		if (i->second.head == head) { inBatch = true; pc = i->second.pc; batchGgtt = i->second.ggtt; }
		inside.erase(i);
	}
	void checkPower(uint32_t v) {                       // skl02d p.409-410
		if (!(v >> 31)) return;
		uint32_t have = __builtin_popcount(cfg.slices);
		if ((v & 1u << 18) && ((v >> 15 & 7) > have || !(v >> 15 & 7))) violate("R_PWR_CLK_STATE asks for %u slices, fuses leave %u", v >> 15 & 7, have);
		if ((v >> 4 & 0xf) > 8 || (v & 0xf) > (v >> 4 & 0xf)) violate("R_PWR_CLK_STATE: EU counts %08x", v);
	}
	// The indirect context batch and the per context batch, both named by the image (skl02c-al p.156-158, p.1083-1088)
	void preamble() {
		uint32_t ind = reg(R_INDIRECT), per = reg(R_BB_PER_CTX);
		if (ind & 0x3f) {
			uint32_t off = reg(R_INDIRECT_OFF) >> 6 & 0x3ff;
			if (off < 5) violate("indirect context offset %u is inside the ring context", off);
			uint64_t at = ind & ~0x3fu, end = at + (ind & 0x3f) * 64;
			counts["indirect-ctx"]++;
			for (int guard = 0; at < end && running && !stuck && guard < 4096; guard++)
				if (!exec(INDIRECT, at)) break;
		}
		if (per & 1) {
			uint64_t at = per & ~0xfffu;
			counts["per-ctx-bb"]++;
			for (int guard = 0; running && !stuck && guard < 4096; guard++)
				if (!exec(INDIRECT, at)) break;
		}
		if (!arbOn && !(per & 1)) violate("indirect context batch leaves arbitration off");
	}

	void save() {
		uint32_t lrca = resident.lrca;
		if (!checkImageMapped(lrca)) return;
		*image(lrca, 5) = ring.head;
		// ASSUMED: the tail is software's and isn't written back (lite restore would lose it otherwise, skl02c-al p.640)
		uint32_t cc = reg(R_CTXCTL);
		*image(lrca, 3) = 0xffff0000u | (cc & 0xfffe);      // ASSUMED: a saved image restores its engine state
		if (!(cc & 4)) {
			for (auto &s : slots()) {
				if (s.first == notSaved) continue;
				*image(lrca, s.second) = s.first;
				*image(lrca, s.second + 1) = masked(s.first) ? 0xffff0000u | reg(s.first) : reg(s.first);
				if (measured && s.first == R_MI_MODE) *image(lrca, s.second + 1) = 0xfeff0000u | (reg(s.first) & ~0x100u);  // 3e92
			}
			// the far end of what the engine writes: by the layout table, or as far as 3e92 got
			*image(lrca, measured ? 0x166c : 0x514f) = 0x57a7e000;
		}
		for (uint32_t dw = 16; dw < 28; dw += measured && dw < 23 ? 2 : 1)     // skl02d p.411; 3e92 wrote 16, 18, 20, 22
			if (dw < 23 || !measured)
			if (uint32_t *p = ggttPtr(lrca + dw * 4, "context status page")) *p = 0x57a70000 + dw;
		images[lrca] = imageWords(lrca);
	}
	uint64_t busAt(uint32_t addr) const {
		uint32_t i = addr / PAGE;
		return i < entries && (ggtt[i] & 1) ? ggtt[i] & 0x7ffffff000ull : 0;
	}
	// Until the status entry is out the image is the engine's: not to be edited, moved or given back
	void checkUntouched() {
		for (uint32_t i = 0; i < switchPages.size(); i++)
			if (busAt(resident.lrca + i * PAGE) != switchPages[i])
				violate("global entries of a context changed while the engine is still switching it out");
		if (imageWords(resident.lrca) != switchImage) violate("context image edited while the engine is still switching it out");
	}
	bool stepSwitch() {
		if (switchAt > t) return false;
		engineAt = std::max(engineAt, switchAt);        // in the engine's time, so one long delay covers both steps
		checkUntouched();
		if (!saved) {
			save();
			saved = true;
			switchImage = imageWords(resident.lrca);
			switchAt = engineAt + 100000;          // the report comes later still
		} else {
			switching = false;
			leave(switchWhy);
		}
		return true;
	}

	// ---- context status, skl06 p.24-26, skl02d p.134-135, p.285 ----
	void status(uint32_t reason, uint32_t id) {
		csbWrite = measured && csbWrite == 7 ? 0 : (csbWrite + 1) % 6;     // ASSUMED: after 7 comes entry 0
		if (measured && (reason & 0x10)) reason |= 0x800;                 // 3e92: reasons 814h, 818h
		counts["csb"]++;
		lastReason = reason & 0x1ff;
		regs[R_CSB + csbWrite * 8] = reason;
		regs[R_CSB + csbWrite * 8 + 4] = id;
		uint32_t hws = reg(R_HWS_PGA);
		uint32_t *p = ggttPtr(hws, "global status page");
		if (!p) return;
		p[16 + csbWrite * 2] = reason;
		p[17 + csbWrite * 2] = id;
		p[31] = csbWrite;
		event(1u << 8);                                 // skl06 p.24: every entry raises the context switch interrupt
	}
	void takePending(uint32_t reason, uint32_t id) {
		cur[0] = next[0];
		cur[1] = next[1];
		active = 0;
		pending = false;
		if (measured && reason == 1) id = 0;                             // 3e92
		status(reason, id);
		restore(cur[0]);
	}
	// The running context leaves. why: 1 preempted, 0x10 complete
	void switchOut(uint32_t why) {
		if (why == 0x10) {
			if (!arbOn) violate("context ran out of commands with arbitration off");        // skl02a p.915
			if (dirty) violate("context switched out with a client's writes not flushed (CS stall with RT, depth and DC flush)"); // skl07 p.48-49
		} else
			preempted.insert(resident.lrca);
		if (inBatch) inside[resident.lrca] = { ring.head, pc, batchGgtt };
		inBatch = false;
		dirty = false;
		if (!slowSave) {
			save();
			leave(why);
			return;
		}
		switching = true;
		saved = false;
		switchWhy = why;
		switchAt = engineAt + 300000;
		switchImage = imageWords(resident.lrca);
		switchPages.clear();
		switchRing.clear();
		for (uint32_t i = 0; i < IMAGE_PAGES; i++) switchPages.push_back(busAt(resident.lrca + i * PAGE));
		for (uint32_t o = 0; o < ring.size(); o += PAGE) switchRing.push_back(busAt(ring.start + o));
	}
	void leave(uint32_t why) {
		running = false;
		uint32_t id = resident.id;
		if (why == 0x10 && !pending && active == 0 && cur[1].valid) {
			active = 1;
			status(0x10 | 4, id);
			restore(cur[1]);
		} else if (pending)
			takePending(why == 1 ? 1 : 0x10 | 2, id);
		else
			status(why | 8, id);
	}
	bool mayPreempt() const { return !switching && pending && arbOn && !(reg(R_RESET_CTRL) & 1); }

	// ---- commands ----
	void privRegCheck(uint32_t r) {
		if (!known(r)) violate("command names register %x which the notes don't have", r);
	}
	static bool userReg(uint32_t r, bool forced, uint32_t f) {      // skl06 p.49-50
		if (forced && r == f) return true;
		return (r >= 0x7000 && r <= 0x7008) || r == 0x7034 || r == 0xe400 || r == 0xe404 || r == R_L3SQC4 || r == R_NOPID || r == R_INSTPM ||
		       (r >= 0x2300 && r <= 0x2344) || (r >= 0x22c8 && r <= 0x22fc) || (r >= 0x2448 && r <= 0x2454) || (r >= 0x5200 && r <= 0x528c) ||
		       (r >= 0x2400 && r <= 0x2418) || r == 0x241c || r == 0x23bc || (r >= 0x2420 && r <= 0x2440) || (r >= 0x2500 && r <= 0x2508) ||
		       r == 0x2290 || r == 0x2158 || (r >= R_GPR && r < R_GPR + 0x80) || r == 0x2360 || r == 0x2364 || r == 0x2b00 ||
		       (r >= 0x91b8 && r <= 0x91c4);
	}
	// SPEC D10: slot 0 opens 7014h, which is saved with the context; every other slot stays on NOPID, its default
	static bool slotMayOpen(uint32_t slot, uint32_t r) { return !r || r == R_NOPID || (!slot && r == 0x7014); }
	bool userWritable(uint32_t r) const {
		for (uint32_t i = 0; i < 12; i++)
			if (userReg(r, true, reg(R_NONPRIV + i * 4) & 0x3fffffc)) return true;
		return userReg(r, false, 0);
	}
	// A register write by a command
	void cmdWrite(Src src, uint32_t r, uint32_t v) {
		if (src == BATCH_PPGTT) {
			if (!userWritable(r)) { counts["dropped-privileged"]++; return; }
		} else {
			privRegCheck(r);
			if (r == R_TAIL || r == R_HEAD || r == R_START || r == R_CTL || r == R_ELSP || r == R_GFX_MODE || r == R_GDRST)
				violate("command writes register %x", r);
			tableWrite(r, v);
		}
		setReg(r, v);
	}
	bool memRead(Src src, bool global, uint64_t a, uint32_t *v) {
		uint32_t *p = global ? ggttPtr((uint32_t)a, "command", false) : ppgtt(a, false);
		if (!p) { if (!global) fault(a, "read", src); return false; }
		*v = *p;
		return true;
	}
	bool memWrite(Src src, bool global, uint64_t a, uint32_t v) {
		uint32_t *p = global ? ggttPtr((uint32_t)a, "command", false) : ppgtt(a, true);
		if (!p) { if (!global) fault(a, "write", src); return false; }
		*p = v;
		return true;
	}

	bool fetch(Src src, uint64_t at, uint32_t i, uint32_t *v) {
		if (src == RING) {
			uint32_t o = ((ring.head & 0x1ffffc) + i * 4) % ring.size();
			uint32_t *p = ggttPtr(ring.start + o, "ring");
			if (!p) { stuck = true; return false; }
			auto s = ringSeen.find(o);
			if (s == ringSeen.end()) violate("a command in the ring runs past the tail");
			else if (s->second != *p) violate("ring overwritten before the engine had run it (offset %x)", o);
			*v = *p;
			return true;
		}
		if (src == BATCH_PPGTT) return memRead(src, false, at + i * 4, v);
		if (!memRead(src, true, at + i * 4, v)) { stuck = true; return false; }
		return true;
	}

	static uint32_t length(uint32_t h) {
		if (h >> 29 == 3) return (h & 0xff) + 2;
		uint32_t op = h >> 23 & 0x3f;
		if (op < 0x10) return 1;
		if (op == 0x20) return (h & 0x3ff) + 2;
		return (h & 0xff) + 2;
	}

	// One command. at: batch address, advanced. False: the buffer ended or nothing more can be done
	bool exec(Src src, uint64_t &at) {
		uint32_t d[64] = {};
		if (!fetch(src, at, 0, d)) return false;
		uint32_t h = d[0], n = length(h), op = h >> 23 & 0x3f;
		bool priv = src != BATCH_PPGTT;
		auto bad = [&](const char *why) {
			if (priv) violate("%s (command %08x in the %s)", why, h, src == RING ? "ring" : "core's batch");
			else counts["client-bad-command"]++;
			stuck = true;
			return false;
		};
		if (n > 64) return bad("command too long");
		for (uint32_t i = 1; i < n; i++)
			if (!fetch(src, at, i, d + i)) return false;
		uint64_t self = at;
		auto done = [&] {
			if (src == RING) {
				uint32_t o = ring.head & 0x1ffffc, wrap = ring.head >> 21;
				for (uint32_t i = 0; i < n; i++) ringSeen.erase((o + i * 4) % ring.size());
				o += n * 4;
				if (o >= ring.size()) { o -= ring.size(); wrap++; counts["ring-wrap"]++; }
				ring.head = (wrap & 0x7ff) << 21 | o;
			} else
				at += n * 4;
		};
		if (h >> 29 == 3) {
			if (h != 0x7a000004) return bad("3D command the model doesn't run");
			pipeControl(src, d);
			done();
			return !stuck;
		}
		if (h >> 29) return bad("unknown command type");
		switch (op) {
		case 0x00: break;
		case 0x02: counts["user-interrupt"]++; event(1); break;                         // skl02a p.1028
		case 0x05:                                                                      // MI_ARB_CHECK
			if (src == INDIRECT) violate("MI_ARB_CHECK in an indirect or per context batch");    // skl02c-al p.1083
			done();
			if (src != INDIRECT && mayPreempt()) { switchOut(1); return false; }
			return true;
		case 0x07:                              // MI_REPORT_HEAD, skl02a p.985: not privileged, "must not" be in a batch
			counts["report-head"]++;
			if (uint32_t *p = ggttPtr(resident.lrca + 16, "context status page")) *p = ring.head;
			break;
		case 0x08:                                                                      // MI_ARB_ON_OFF, skl02a p.915
			if (!priv) { counts["dropped-privileged"]++; break; }
			if (h & 0x7ffffe) violate("MI_ARB_ON_OFF reserved bits");
			arbOn = h & 1;
			break;
		case 0x0a:
			done();
			if (src == RING) return bad("MI_BATCH_BUFFER_END in the ring");
			if (src == INDIRECT) return false;
			inBatch = false;
			return false;
		case 0x1c: {                                                                    // MI_SEMAPHORE_WAIT, skl02a p.996-998
			bool global = h >> 22 & 1;
			if (n != 4 || (h & 0x3f0000) || (d[2] & 3)) return bad("MI_SEMAPHORE_WAIT badly formed");
			if (src == INDIRECT) return bad("semaphore wait in an indirect or per context batch");
			if (global && !priv) { counts["dropped-privileged"]++; break; }
			uint32_t v, cmp = h >> 12 & 7;
			if (!memRead(src, global, (uint64_t)d[3] << 32 | d[2], &v)) return false;
			bool ok = cmp == 0 ? v > d[1] : cmp == 1 ? v >= d[1] : cmp == 2 ? v < d[1] : cmp == 3 ? v <= d[1] : cmp == 4 ? v == d[1] : v != d[1];
			if (!(h >> 15 & 1)) ok = false;         // signal mode: nobody signals here
			if (!ok) {
				waiting = true;
				if (!arbOn) violate("waiting with arbitration off");                    // skl02a p.915
				return false;
			}
			waiting = false;
			break;
		}
		case 0x20: {                                                                    // MI_STORE_DATA_IMM, skl02a p.1004
			bool global = h >> 22 & 1, qword = h >> 21 & 1;
			uint64_t a = (uint64_t)(d[2] & 0xffff) << 32 | d[1];
			if (n != (qword ? 5u : 4u) || (a & (qword ? 7 : 3))) return bad("MI_STORE_DATA_IMM badly formed");
			if (global && !priv) { counts["dropped-privileged"]++; break; }
			if (!memWrite(src, global, a, d[3])) return false;
			if (qword && !memWrite(src, global, a + 4, d[4])) return false;
			break;
		}
		case 0x21: {                                                                    // MI_STORE_DATA_INDEX, skl02a p.1007-1008
			if (!priv) { counts["dropped-privileged"]++; break; }
			if ((n != 3 && n != 4) || (d[1] & ~0xffcu) || d[1] < 64) return bad("MI_STORE_DATA_INDEX badly formed or into the engine's words");
			uint32_t base = h >> 21 & 1 ? resident.lrca : reg(R_HWS_PGA);
			for (uint32_t i = 2; i < n; i++) memWrite(src, true, base + d[1] + (i - 2) * 4, d[i]);
			break;
		}
		case 0x22:                                                                      // MI_LOAD_REGISTER_IMM, skl02a p.958
			if ((n & 1) == 0 || (h & 0x7fff00)) return bad("MI_LOAD_REGISTER_IMM badly formed");
			for (uint32_t i = 1; i + 1 < n; i += 2) {
				if (d[i] & ~0x7ffffcu) return bad("register offset has reserved bits");
				cmdWrite(src, d[i], d[i + 1]);
			}
			break;
		case 0x24: case 0x29: {                                                         // store / load register memory
			bool global = h >> 22 & 1;
			uint64_t a = (uint64_t)(d[3] & 0xffff) << 32 | d[2];
			if (n != 4 || (a & 3) || (d[1] & ~0x7ffffcu)) return bad("register to memory command badly formed");
			if (global && !priv) { counts["dropped-privileged"]++; break; }
			if (priv) privRegCheck(d[1]);
			if (op == 0x24) {                       // skl06 p.48: a client may read any register
				if (!memWrite(src, global, a, regValue(d[1]))) return false;
			} else {
				uint32_t v;
				if (!memRead(src, global, a, &v)) return false;
				cmdWrite(src, d[1], v);
			}
			break;
		}
		case 0x2a:
			if (n != 3) return bad("MI_LOAD_REGISTER_REG badly formed");
			cmdWrite(src, d[2], reg(d[1]));
			break;
		case 0x31: {                                                                    // MI_BATCH_BUFFER_START, skl02a p.926-930
			uint64_t a = (uint64_t)d[2] << 32 | d[1];
			bool pp = h >> 8 & 1;
			if (n != 3 || (a & 3)) return bad("MI_BATCH_BUFFER_START badly formed");
			if (src == INDIRECT) return bad("batch start in an indirect or per context batch");
			if (h & 0x7ffe00 & (priv ? ~0u : 0u)) return bad("batch start: second level, offset, predication or streamer bits");
			if (h & 0x400000) return bad("second level batch: not modelled");
			if (priv && (a >> 47 & 1 ? (a >> 48) != 0xffff : (a >> 48) != 0)) violate("batch address %llx isn't canonical", (unsigned long long)a);
			a &= 0xfffffffffffcull;
			if (src == RING) {
				done();
				inBatch = true;
				batchGgtt = !pp;
				pc = a;
				if (!pp) {
					uint32_t i = (uint32_t)a / PAGE;    // the only global batches are the core's own
					if (i >= entries || !(ggtt[i] & 1) || !pages[ggtt[i] & 0x7ffffff000ull].driver)
						violate("batch started as privileged from memory that isn't the core's (address space bit)");
					counts["privileged-batch"]++;
				} else
					clientBatch();
				return true;
			}
			if (src == BATCH_PPGTT) pp = true;      // skl02a p.927: a child of a PPGTT batch stays PPGTT
			batchGgtt = !pp;
			if (a == self) { spinning = true; counts["spin"]++; }
			at = a;
			return true;
		}
		default:
			return bad("command the model doesn't run");
		}
		done();
		return !stuck;
	}

	void clientBatch() {
		counts["client-batch"]++;
		dirty = true;
		flushed = 0;
		if (needInval) violate("client batch after a reset without a TLB invalidate first");           // kbl05 p.135
		if (needRo) violate("client batch after a reset without a read-only cache invalidate first"); // skl07 p.749
		if (needRoCtx) violate("client batch without a read-only cache invalidate since its context came in");  // skl07 p.48
		if (!(reg(R_GFX_MODE) & 0x8000)) violate("client batch without execlists");
		lastClientRoot = ring.root;
		askedAtBatch = requested();
		if (reg(0xa024) == 0xd92 && reg(0xa168) != 0x7fffffff) violate("frequency logic on with its interrupts not all masked");   // F.L19
		if (!cfg.keepCacheTables) checkTables();
		for (uint32_t i = 0; i < 12; i++) {             // skl02c-al p.674-679: each slot opens one more register to this batch
			uint32_t a = reg(R_NONPRIV + 4 * i) & 0x3fffffc;
			if (!slotMayOpen(i, a)) violate("client batch runs with FORCE_TO_NONPRIV opening register %x in slot %u", a, i);
		}
		for (uint32_t r : { 0x20d4u, 0x20e0u, 0x9044u, 0x9424u, 0x4090u, 0x4ab0u, 0x83a4u, 0xb004u, 0xb008u, 0xb11cu, 0x0d00u, 0x2580u, 0x7004u, 0x7014u, 0x7034u, 0x7300u, 0x7304u, 0x9400u, 0x940cu, 0xb118u, 0xe184u, 0x4ab8u, 0x9430u })
			atBatch[r] = reg(r);
	}

	// skl02a p.1057-1064, skl07 p.48-53
	void pipeControl(Src src, const uint32_t *d) {
		uint32_t f = d[1], ps = f >> 14 & 3;
		bool priv = src != BATCH_PPGTT, stall = f >> 20 & 1, lri = f >> 23 & 1, global = f >> 24 & 1, index = f >> 21 & 1;
		if (priv) {
			if (f & (1u << 19 | 1u << 6 | 1u << 17 | 1u << 22 | 1u << 25 | 7u << 28)) violate("PIPE_CONTROL reserved bits: %08x", f);
			if (f & 1u << 27) counts["pipe-control-bit-27"]++;       // F.L12: reserved in the manual, the other driver sets it
			if ((f & 1u << 18) && !stall && !ps) violate("TLB invalidate without CS stall or post-sync does nothing");
			if ((f & 1u << 18) && !stall) counts["tlb-invalidate-without-stall"]++;
			if ((f & (1u << 16 | 1u << 9)) && !stall) violate("media state clear or ISP disable needs CS stall");
			if ((f & 1u << 4) && !ps) violate("VF invalidate needs a post-sync write");
			if ((f & 1u << 13) && ((f & 1u << 12) || ps != 2)) violate("depth stall only with a depth count, never with RT flush");
			if ((f & 1u << 26) && ps != 1) violate("LLC flush needs a write immediate");
			if (lri && ps) violate("LRI post-sync with a post-sync operation");
			if (index && !ps) violate("store data index without post-sync write");
			if (!lri && ps && (d[2] & 7)) violate("PIPE_CONTROL write address isn't QWord aligned");
		}
		if ((f & 1u << 4) && priv && !lastNull) violate("VF invalidate without a null PIPE_CONTROL before it");
		lastNull = f == 0;
		if ((f & 1u << 18) && (stall || ps)) { invalidate(); needInval = false; }
		if (f & (1u << 11 | 1u << 10 | 1u << 3 | 1u << 2)) needRo = needRoCtx = false;
		if (stall) flushed |= f & 0x1021;                               // RT (12), DC (5), depth (0), in one or more
		if (flushed == 0x1021) dirty = false;
		if (stall && (f & 1u << 5) && (reg(R_L3SQC4) & 1u << 21) && src == INDIRECT) counts["wa-0572"]++;     // skl16 p.17
		if (f & 1u << 8) counts["notify"]++;
		struct Notify { Chip *c; bool on; ~Notify() { if (on) c->event(1u << 4); } } after{ this, (f & 1u << 8) != 0 };   // after the write
		if (lri) {
			cmdWrite(src, d[2] & 0x7ffffc, d[4]);
			return;
		}
		if (!ps) return;
		if (!priv && (global || index)) { counts["dropped-privileged"]++; return; }
		uint64_t a = (uint64_t)(d[3] & 0xffff) << 32 | (d[2] & ~3u);
		bool g = global;
		if (index) {
			if (a >= PAGE || a < 64) { violate("store data index %llx is outside the free part of the status page", (unsigned long long)a); return; }
			a += global ? reg(R_HWS_PGA) : resident.lrca;
			g = true;
		}
		uint64_t v = ps == 1 ? (uint64_t)d[5] << 32 | d[4] : timestamp();
		if (memWrite(src, g, a, (uint32_t)v)) memWrite(src, g, a + 4, (uint32_t)(v >> 32));
	}
	bool lastNull = false;
	bool lineUp = false, edgePending = false, inIsr = false;
	uint64_t edgeAt = 0;
	// MSI: one message when the gated sum goes from nothing to something with the master on (skl12 p.154)
	void line() {
		bool up = master && ((irqIir & irqIer) != 0 || (deIir & deIer) != 0);
		if (up && !lineUp) { edgePending = true; edgeAt = t; edges++; }
		lineUp = up;
	}
	void deliver() {
		if (!edgePending || inIsr || !onEdge || t < edgeAt + lateNs) return;
		edgePending = false;
		if (loseEdges) return;
		inIsr = true;
		handled++;
		onEdge();
		inIsr = false;
	}
	static bool isIrqReg(uint32_t r) { return r >= 0x44200 && r <= 0x4430c; }
	void inIsrNot(const char *what) { if (inIsr) violate("%s in interrupt context", what); }
	uint32_t irqRead(uint32_t r) {
		switch (r) {
		case 0x44200:                                   // skl02c-mz p.35-37
			return (master ? 1u << 31 : 0) | ((irqIir & irqIer & 0xffff) ? 1 : 0) | ((irqIir & irqIer & 0xffff0000) ? 2 : 0) |
			       ((deIir & deIer) ? 1u << 16 : 0);
		case 0x44304: return irqImr;
		case 0x44308: return irqIir;
		case 0x4430c: return irqIer;
		case 0x44400: return 0;
		case 0x44404: return deImr;
		case 0x44408: return deIir;
		case 0x4440c: return deIer;
		}
		return 0;                                       // 44300h: live status, pulses are gone
	}
	void irqWrite(uint32_t r, uint32_t v) {
		switch (r) {
		case 0x44200: violate("the core writes the master interrupt control"); return;        // SPEC D20
		case 0x44304:
			if ((v ^ irqImr) >> 16) violate("44304h: the blitter's half changed (%08x)", v);
			irqImr = v;
			break;
		case 0x44308:
			if (v >> 16) violate("44308h: a blitter interrupt cleared (%08x)", v);
			{
				uint32_t cleared = irqIir & v & ~stuckIir;
				irqIir &= ~cleared;
				line();
				uint32_t again = (irqQueued & cleared) | (storm ? cleared : 0);
				irqQueued &= ~cleared;
				irqIir |= again;
			}
			break;
		case 0x4430c:
			if ((v ^ irqIer) >> 16) violate("4430Ch: the blitter's half changed (%08x)", v);
			irqIer = v;
			break;
		case 0x44400: case 0x44404: case 0x44408: case 0x4440c: violate("the core writes a display interrupt register (%x)", r); return;
		default: violate("write of the read only interrupt register %x", r); return;
		}
		line();
	}
	uint32_t runStep = 0, mbData = 0, mbData1 = 0, mbCommand = 0, mbStatus = 0;
	uint64_t clockAt = 0, mbDone = 0, mbFirst = 0;
	bool mbFailed = false;
	uint32_t dropped = 0;               // where a write to a read only page goes on the measured chip
	void measuredDefaults() {           // 3e92: the values after its reset and before the core's first write
		for (uint32_t i = 0; i < 12; i++) regs[R_NONPRIV + 4 * i] = R_NOPID;
		regs[0x2580] = 1;
		regs[0xe100] = 0x8040;
		regs[0xe188] = 0x8038;
		for (uint32_t n : { 0u, 1u, 2u, 3u, 62u, 63u }) regs[0xc800 + 4 * n] = llcDefault(n);
		regs[0x7004] = 0x2980;
		regs[0x7300] = 0x0800;
		regs[0xe4f0] = 0x0020;
		regs[0x7034] = 0x60000060;
		regs[R_L3SQC4] = 0x40400000;
	}
	uint32_t regValue(uint32_t r) const { return r == stuckReg ? 0 : measured && r == 0xe4f0 ? 0xffff0000u | reg(r) : reg(r); }

	// ---- the engine in time ----
	bool step() {
		if (switching) return stepSwitch();
		if (pending && !(reg(R_RESET_CTRL) & 1)) {
			if (!running) {
				if (t < pendingAt) return false;
				takePending(1, 0xdeadbeef);             // idle to active: the other fields are undefined (skl02d p.135)
				return true;
			}
			if (next[0].lrca == resident.lrca && t >= pendingAt) {       // skl02c-al p.639-640
				liteRestore();
				return true;
			}
		}
		if (!running || stuck || (reg(R_MI_MODE) & 0x100)) return false;
		if (spinning) return false;
		if (waiting && mayPreempt()) { switchOut(1); return true; }
		if (inBatch) {
			Src src = batchGgtt ? BATCH_GGTT : BATCH_PPGTT;
			executedSinceReset = true;
			exec(src, pc);
			return !waiting && !stuck;
		}
		if ((ring.head & 0x1ffffc) == ring.tail) {
			if (reg(R_RESET_CTRL) & 1) return false;    // no switch while a reset is being prepared (skl02c-mz p.766)
			switchOut(0x10);
			return true;
		}
		executedSinceReset = true;
		uint64_t none = 0;
		exec(RING, none);
		return !waiting && !stuck;
	}
	void liteRestore() {
		uint32_t before = ring.tail, size = ring.size(), head = ring.head & 0x1ffffc;
		uint32_t id = resident.id;
		cur[0] = next[0];
		cur[1] = next[1];
		active = 0;
		pending = false;
		resident = cur[0];
		counts["lite-restore"]++;
		status(1 | 0x8000, id);                          // skl06 p.24: preempted + lite restore
		if (!sampleTail()) { stuck = true; return; }
		if (ring.tail == before) counts["lite-restore-tail-not-advanced"]++;                  // WaIdleLiteRestore, F.L4
		else if ((ring.tail - head + size) % size < (before - head + size) % size) violate("lite restore moves the ring tail backwards");
	}
	void run() {
		clockRun();
		for (auto &d : fw)
			if (d.ack != d.req && t >= d.at) d.ack = d.req;
		if (tlbBusy && t >= tlbAt) {
			for (auto &k : dropTlb) tlb.erase(k);
			for (uint64_t p : dropWalk) walkCache.erase(p);
			counts["tlb-invalidate"]++;
			tlbBusy = false;
			needInval = false;
		}
		if (resetPending && t >= resetAt && !resetStuck) engineReset();
		if (allOnes) return;
		if (engineAt > t) return;
		if (!engineAt) engineAt = t;
		while (engineAt <= t) {
			if (!step()) { engineAt = t + 1; break; }
			if (diesAtStep && running && running_step() >= diesAtStep) stuck = true;
			engineAt += cost();
		}
	}
	void clearEngine() {
		running = pending = inBatch = waiting = spinning = stuck = dirty = switching = false;
		images.clear();
		arbOn = true;
		portN = 0;
		ccid = 0;
		cur[0] = cur[1] = Desc{};
		preempted.clear();
		inside.clear();
		ringSeen.clear();
		lastReason = 0;
		executedSinceReset = false;
		ring = Ring{};
	}
	// What an engine reset loses isn't listed (skl02c-mz p.766, H.11). ASSUMED: every register of the engine, so F.L6 has to be followed
	void engineReset() {
		resetPending = false;
		counts["reset"]++;
		std::unordered_map<uint32_t, uint32_t> kept;        // 3e92: the same across its reset, C800h's table among them
		if (measured) {
			for (uint32_t at : { R_HWSTAM, R_IMR, R_EMR }) kept[at] = reg(at);
			kept[0x2b00] = reg(0x2b00);
			for (uint32_t n = 0; n < 64; n++) kept[0xc800 + 4 * n] = reg(0xc800 + 4 * n);
		}
		for (auto i = regs.begin(); i != regs.end();) {
			uint32_t r = i->first;
			// ASSUMED: what clients may write outside their image survives, L3SQCREG4 (B118h) and 2B00h among it
			bool engine = r != R_L3SQC4 && ((r >= 0x2000 && r < 0x2800) || (r >= 0x5200 && r < 0x8000) || (r >= 0x8300 && r < 0x8500) ||
			              (r >= 0xb000 && r < 0xb480) || (r >= 0xc800 && r < 0xc900) || (r >= 0xe000 && r < 0xe900));
			i = engine ? regs.erase(i) : std::next(i);
		}
		junkSlots();                                    // ASSUMED: nothing says what a reset leaves in them (H.16.5)
		regs[R_IMR] = 0xffffffff;
		if (irqResetClears) {
			irqImr = (irqImr & 0xffff0000) | 0xffff;
			irqIer &= 0xffff0000;
			irqIir &= 0xffff0000;
			irqQueued &= 0xffff0000;
			line();
		}
		tableDefaults();
		clearEngine();
		csbWrite = (uint32_t)(t >> 7) % 6;              // F.L3: the value after a reset isn't stated
		if (measured) {
			measuredDefaults();
			for (auto &k : kept) regs[k.first] = k.second;
			csbWrite = 7;                               // 3e92: the pointer register read 00000007
		}
		needInval = needRo = true;                      // kbl05 p.135, skl07 p.749
	}

	// ---- execlist submission, skl02c-al p.639-640, skl02d p.130-133 ----
	Desc decode(uint32_t hi, uint32_t lo, int el) {
		Desc d;
		d.raw = (uint64_t)hi << 32 | lo;
		d.valid = lo & 1;
		d.lrca = lo & ~0xfffu;
		d.id = hi;
		if (!d.valid) return d;
		if ((lo >> 3 & 3) != 3) violate("descriptor %d: addressing mode isn't legacy 64 bit", el);
		if (!(lo & 0x100)) violate("descriptor %d: privilege access (PPGTT) bit clear", el);
		if (lo & 0xc0) violate("descriptor %d: fault handling must be fault and hang", el);
		if (lo & 0xe20) violate("descriptor %d: reserved bits %08x", el, lo);
		if (hi & 3u << 21) violate("descriptor %d: context id bits 53, 54 must be zero", el);
		if (d.lrca / PAGE < cfg.border) violate("descriptor %d: context inside the display's part", el);
		return d;
	}
	void submit() {
		Desc e1 = decode(port[0], port[1], 1), e0 = decode(port[2], port[3], 0);
		counts["elsp"]++;
		if (!(reg(R_GFX_MODE) & 0x8000)) { violate("execlist submitted with execlists off (GFX_MODE)"); return; }
		if (!e0.valid) { violate("execlist with element 0 not valid"); return; }
		if (e1.valid && (e1.lrca == e0.lrca || e1.id == e0.id)) violate("the two elements are the same context");
		if (pending) violate("execlist submitted while one is pending");                     // skl06 p.19
		if (reg(R_RESET_CTRL) & 1) violate("execlist submitted while a reset is being prepared");
		if (resetPending) violate("execlist submitted during the reset");
		if (!reg(R_HWS_PGA)) violate("execlist submitted without a global status page");
		if (barriers == barriersAtSubmit) violate("execlist submitted without a barrier since the last one");  // F.L4
		barriersAtSubmit = barriers;
		next[0] = e0;
		next[1] = e1;
		pending = true;
		pendingAt = t + 3000;                            // not current at once (skl06 p.20)
		bool lite = running && e0.lrca == resident.lrca;
		if (running && !lite && e0.id == resident.id) violate("another context with the running context's id");
		if (!lite) {
			for (const Desc *e : { &e0, &e1 }) {
				if (!e->valid) continue;
				uint32_t i = (e->lrca + PAGE) / PAGE;
				if (i < entries && (ggtt[i] & 1) && alive(ggtt[i] & 0x7ffffff000ull)) {
					const uint32_t *p = (const uint32_t *)pages[ggtt[i] & 0x7ffffff000ull].host;
					if ((p[5] & 0x1ffffc) == (p[7] & 0x1ffff8)) counts["submit-empty"]++;      // legal (skl02c-al p.639), APL forbids
				}
			}
		}
	}

	// ---- MMIO ----
	static bool known(uint32_t r) {
		static const uint32_t ranges[][2] = {
			{ 0x0d00, 0x0d00 }, { 0x0d84, 0x0d88 }, { 0x0fdc, 0x0fdc }, { 0x2028, 0x203c }, { 0x2050, 0x2050 }, { 0x205c, 0x2080 }, { 0x2088, 0x2098 },
			{ 0x209c, 0x20c8 }, { 0x20d0, 0x20e4 }, { 0x2110, 0x2184 }, { 0x21a8, 0x21a8 }, { 0x21c0, 0x21c8 }, { 0x2230, 0x2248 },
			{ 0x2250, 0x225c }, { 0x2270, 0x2290 }, { 0x229c, 0x22a4 }, { 0x22c8, 0x22fc }, { 0x2300, 0x2364 }, { 0x2370, 0x23bc },
			{ 0x2400, 0x2454 }, { 0x24d0, 0x24fc }, { 0x2500, 0x2508 }, { 0x2580, 0x2580 }, { 0x2600, 0x267c }, { 0x2b00, 0x2b00 },
			{ 0x4024, 0x4024 }, { 0x4080, 0x4094 }, { 0x40e0, 0x40ec }, { 0x4260, 0x4260 }, { 0x4aac, 0x4ab8 }, { 0x4dd4, 0x4df4 },
			{ 0x5200, 0x528c }, { 0x5524, 0x5524 }, { 0x7000, 0x7034 }, { 0x7100, 0x7100 }, { 0x7300, 0x7304 }, { 0x8300, 0x84fc },
			{ 0x9094, 0x9094 }, { 0x90a4, 0x90a4 }, { 0x911c, 0x913c }, { 0x91b8, 0x91c4 }, { 0x9400, 0x9430 }, { 0x940c, 0x941c },
			{ 0xa188, 0xa188 }, { 0xa270, 0xa278 }, { 0xb004, 0xb11c }, { 0xc800, 0xc8fc }, { 0xe100, 0xe4f0 }, { 0x44200, 0x44310 },
			{ 0x101008, 0x101008 }, { 0x4a30, 0x4a30 }, { 0x9008, 0x9008 }, { 0x9044, 0x9044 }, { 0x9424, 0x9424 },
			{ 0xa008, 0xa00c }, { 0xa01c, 0xa01c }, { 0xa024, 0xa030 }, { 0xa068, 0xa070 }, { 0xa168, 0xa168 }, { 0x138124, 0x13812c },
			{ 0x145998, 0x145998 }, { 0x44400, 0x4440c }, { 0xa26c, 0xa26c }, { 0x44074, 0x44074 }, { 0x108040, 0x108040 }, { 0x130044, 0x130044 },
		};
		if (r & 3) return false;
		for (auto &x : ranges)
			if (r >= x[0] && r <= x[1]) return true;
		return false;
	}
	static int domains(uint32_t r) {                    // skl13 p.4
		if (r == R_FW_GT || r == R_FW_MEDIA || r == R_FW_RENDER || (r >= 0x0b00 && r < 0x2000) || r >= 0x40000) return 0;
		if (r >= 0x9480 && r <= 0x94cc) return D_MEDIA;
		if (r >= 0x9400 && r <= 0x97ff) return D_RENDER | D_MEDIA;
		if ((r >= 0x2000 && r <= 0x26ff) || (r >= 0x3000 && r <= 0x3fff) || (r >= 0x5200 && r <= 0x7fff) || (r >= 0x8140 && r <= 0x815f) ||
		    (r >= 0x8300 && r <= 0x84ff) || (r >= 0x8c00 && r <= 0x8cff) || (r >= 0xb000 && r <= 0xb47f) || (r >= 0xe000 && r <= 0xe8ff) ||
		    (r >= 0x24400 && r <= 0x247ff)) return D_RENDER;
		if ((r >= 0x8130 && r <= 0x813f) || (r >= 0x8800 && r <= 0x89ff) || (r >= 0xd000 && r <= 0xd7ff) || (r >= 0x12000 && r <= 0x13fff) ||
		    (r >= 0x1a000 && r <= 0x1e9ff) || (r >= 0x30000 && r <= 0x3ffff)) return D_MEDIA;
		return D_GT;
	}
	bool awake(uint32_t r) const {
		int d = domains(r);
		return (!(d & D_RENDER) || fw[0].ack) && (!(d & D_MEDIA) || fw[1].ack) && (!(d & D_GT) || fw[2].ack);
	}
	void tick(uint64_t ns) {
		deliver();
		t += ns;
		if (t - callStart > 30000000000ull || ++callOps > 20000000) {
			fprintf(stderr, "sim: VIOLATION a wait without limit (30 s of simulated time or 2e7 operations inside one call)\n");
			abort();
		}
		run();
	}

	// what may be touched: from the handler only the render engine's interrupt path; with the field off none of it at all
	void irqRules(uint32_t r, bool write, uint32_t v) {
		if (inIsr && !(isIrqReg(r) || (r == R_IMR))) violate("register %x touched in interrupt context", r);
		if (!cfg.interrupts) {
			if (isIrqReg(r)) violate("interrupt register %x touched although no interrupts were asked for", r);
			if (write && r == R_IMR && v != 0xffffffff) violate("an engine interrupt unmasked although none was asked for (20A8h)");
		}
	}
	uint32_t rd(uint32_t r) {
		tick(500);
		regReads++;
		irqRules(r, false, 0);
		if (allOnes) return 0xffffffff;
		if (isIrqReg(r) || (r >= 0x44400 && r <= 0x4440c)) {
			uint32_t v = irqRead(r);
			if ((inIsr && slowAck) || slowIrqRegs) { t += 500000; run(); }
			return v;
		}
		if (!known(r)) { violate("read of register %x which the notes don't have", r); return 0; }
		if (!awake(r)) { violate("read of register %x without force wake", r); return 0x5a5a0000 ^ (uint32_t)t; }
		switch (r) {
		case R_ACK_RENDER: return fw[0].ack;
		case R_ACK_MEDIA: return fw[1].ack;
		case R_ACK_GT: return fw[2].ack;
		case R_FW_RENDER: return fw[0].req;
		case R_FW_MEDIA: return fw[1].req;
		case R_FW_GT: return fw[2].req;
		case R_ELSP: violate("read of the write only submit port"); return 0;
		case R_ELSTAT: {                                // skl02c-al p.636-638
			uint32_t v = lastReason << 5 | (arbOn && running && !(measured && inBatch) ? 1u << 16 : 0);
			if (running) v |= (active + 1) << 14 | 1 << 4 | (cur[1].valid ? 1 << 3 : 0);
			if (pending) v |= (running ? 1 << 2 : 0) | 1 << 4;
			if (measured) return v | 1u << 18 | (count("elsp") & 1 ? 2 : 1);     // 3e92: 00044032, reserved bit 18 set
			return v | 1;
		}
		case R_ELSTAT + 4: return running ? resident.id : 0;
		case R_RESET_CTRL: return (reg(r) & 1) | ((reg(r) & 1) && !neverReady && !switching && t >= readyAt ? 2 : 0);    // p.766: a save under way ends first
		case R_GDRST: return resetPending ? 2 : 0;
		case R_TLBCR: return tlbBusy ? 1 : 0;
		case R_MI_MODE: return reg(r) | (!running || stuck || ((reg(r) & 0x100) && t >= idleAt) ? 0x200 : 0);
		case R_HEAD: return ring.head;
		case R_TAIL: return ring.tail;
		case R_START: return ring.start;
		case R_CTL: return ring.ctl;
		case R_ACTHD: return inBatch ? (uint32_t)pc : ring.head & 0x1ffffc;
		case R_TIMESTAMP: return (uint32_t)timestamp();
		case R_CSB_PTR:                                 // F.L3 (the manuals give no layout)
			counts["read-csb-pointer"]++;
			return (reg(r) & 0x700) | csbWrite;
		case 0x911c: return 0;
		case 0x9120: case 0x9134: case 0x9138: case 0x913c: return fuse(r);
		case R_TIMESTAMP + 4: return (uint32_t)(timestamp() >> 32);
		case 0xa26c: return cfg.ctcMode;
		case 0x145998: return cfg.rpCaps;
		case 0xa01c: return running_step() << 23;
		case 0x138124: case 0x138128: case 0x13812c: return mailboxRead(r);
		case 0x44074: return cfg.tsDivide;
		}
		return regValue(r);
	}

	void wr(uint32_t r, uint32_t v) {
		tick(500);
		regWrites++;
		irqRules(r, true, v);
		if (allOnes) return;
		if (isIrqReg(r) || (r >= 0x44400 && r <= 0x4440c)) {
			irqWrite(r, v);
			if ((inIsr && slowAck) || slowIrqRegs) { t += 500000; run(); }
			return;
		}
		if (!known(r)) { violate("write of register %x which the notes don't have", r); return; }
		if (r >= 0xa008 && r <= 0xa168 && r != R_ACK_GT) clockWrites++;
		if (!awake(r) && r != 0xa008 && r != 0xa00c) {      // F.L19: the two requests need no force wake
			if (r >= R_ELSP && r < R_ELSP + 4) counts["elsp-without-forcewake"]++;     // F.L5: the other driver does this
			else { violate("write of register %x without force wake (lost)", r); return; }
		}
		switch (r) {
		case R_FW_RENDER: case R_FW_MEDIA: case R_FW_GT: {      // F.L5, H.2b: [31:16] enables [15:0]
			Fw &d = fw[r == R_FW_RENDER ? 0 : r == R_FW_MEDIA ? 1 : 2];
			uint16_t m = v >> 16;
			if (!m) violate("force wake write without mask bits does nothing");
			d.req = (d.req & ~m) | (v & m);
			d.at = t + (measured ? 312000 : 2000);       // 3e92: force wake answered in 312 us
			return;
		}
		case R_ACK_RENDER: case R_ACK_MEDIA: case R_ACK_GT: case R_ELSTAT: case R_ELSTAT + 4:
		case 0x911c: case 0x9120: case 0x9134: case 0x9138: case 0x913c: case 0xa26c: case 0x44074:
			violate("write of the read only register %x", r);
			return;
		case R_ELSP:
			port[portN++] = v;
			repeatAllowed = false;
			if (portN == 4) { portN = 0; submit(); }
			return;
		case R_GFX_MODE: {                              // skl02c-al p.918-920
			if (!(v >> 16)) violate("GFX_MODE written without mask bits");
			if ((v >> 16 & v) & 1) violate("privilege check disabled (GFX_MODE bit 0)");
			uint32_t before = reg(r);
			setReg(r, v);
			if ((before ^ reg(r)) & 0x8000) {
				if (executedSinceReset || running) violate("execlist enable changed after commands ran, without a reset");
			}
			return;
		}
		case R_MI_MODE:
			if (!(v >> 16)) violate("MI_MODE written without mask bits");
			if ((v >> 16 & v) & 0x100) idleAt = t + 2000;
			setReg(r, v);
			return;
		case R_RESET_CTRL:                              // skl02c-mz p.766-767
			if (v & 0xfffa) violate("RESET_CTRL: ready bit or reserved bits written (%08x)", v);
			if ((v >> 16 & v) & 1 && !(reg(r) & 1)) readyAt = t + (measured ? 1000 : 5000);
			if (!(v & 1) && (v >> 16 & 1)) repeatAllowed = false;
			setReg(r, v);
			return;
		case R_GDRST:                                   // skl02c-al p.781-783
			if (v != 2) { violate("GDRST written with %08x: only the render engine may be reset", v); if (!(v & 2)) return; }
			if ((reg(R_RESET_CTRL) & 1) && !neverReady && !switching && t >= readyAt) {
				repeatAllowed = true;
				if (!(reg(R_MI_MODE) & 0x100) || t < idleAt) {     // F.L6: KBL can hang if a batch is progressing
					if (running && inBatch && !stuck) {
						counts["reset-without-stop-busy"]++;
						violate("render reset of a busy engine without stopping it first");
					} else
						counts["reset-without-stop-idle"]++;
				}
			} else if (repeatAllowed && !(reg(R_RESET_CTRL) & 1)) {
				// skl02c-mz p.766-767: request and ready clear with the engine reset. F.L6 steps 7-8 writes GDRST again all the same
				repeatAllowed = false;
				counts["reset-second-gdrst"]++;
			} else
				violate("render reset without ready for reset");
			if (!resetPending) { resetPending = true; resetAt = t + (measured ? 24000 : 20000); }      // 3e92: 24 us
			return;
		case R_TLBCR:                                   // skl02c-mz p.741
			if (v != 1) violate("TLB control written with %08x", v);
			if (running) counts["tlb-mmio-while-busy"]++;       // F.L9 does it, the manual asks for an idle pipeline
			dropTlb.clear();
			for (auto &e : tlb) dropTlb.push_back(e.first);
			dropWalk.assign(walkCache.begin(), walkCache.end());
			tlbBusy = true;
			tlbAt = t + (tlbRegOnly ? 500000 : measured ? 1000 : 5000);             // 3e92: 1 us
			return;
		case R_CSB_PTR: {
			counts["write-csb-pointer"]++;
			uint32_t m = v >> 16;
			if (!m) violate("context status pointer written without mask bits");
			if (m & 7) {
				if (running || pending) violate("context status write pointer set while the engine works");
				if ((v & 7) > 5) violate("context status write pointer %u of 6 entries", v & 7);
				csbWrite = (v & 7) % 6;
			}
			regs[r] = (reg(r) & ~m) | (v & m & 0x700);
			return;
		}
		case R_HWS_PGA:
			if (v & 0xfff) violate("status page address not 4 KB aligned");
			if (v && (v / PAGE >= entries || v / PAGE < cfg.border)) violate("status page address %08x isn't in our global space", v);
			regs[r] = v;
			return;
		case R_EIR: regs[r] = reg(r) & ~(v & ~0x11u); return;   // skl02c-al p.582: page table and instruction errors stay
		case R_EMR: if ((v & 0xffffff00) != 0xffffff00) violate("EMR bits 31:8 must be 1"); if (!(v & 4)) violate("command privilege violation unmasked"); break;
		case R_FAULT: regs[r] = reg(r) & ~(v & 1); return;
		case R_TAIL: case R_HEAD: case R_START: case R_CTL: violate("ring register %x written by the CPU with execlists", r); return;
		case R_PWR: violate("R_PWR_CLK_STATE written by the CPU"); return;            // skl02c-mz p.639
		case R_GFX_FLSH: counts["gfx-flush"]++; return;
		case 0xa008: case 0xa00c: {                     // F.L19: bits 31:23, within the part's limits
			uint32_t step = v >> 23;
			if (v & 0x7fffff) violate("frequency request with low bits set: %08x", v);
			if (!limitsMakeSense()) violate("a frequency asked for although the part's limits make no sense (%08x)", cfg.rpCaps);
			else if (step < lowStep() || step > highStep()) violate("frequency step %u outside the part's limits %u to %u", step, lowStep(), highStep());
			break;
		}
		case 0xa024: if (v && v != 0xd92) violate("frequency control written with %08x, not 0D92h", v); break;
		case 0xa01c: case 0xa26c + 0x100000: case 0x145998: violate("write of the read only register %x", r); return;
		case 0x138124: case 0x138128: case 0x13812c: mailboxWrite(r, v); return;
		case 0x4a30: case 0x9008: case 0xb100: violate("register %x written, which nothing says to (F.L23)", r); return;
		}
		if (r >= R_NONPRIV && r < R_NONPRIV + 48) {       // skl02c-al p.674-679; opening anything else would end isolation
			uint32_t a = v & 0x3fffffc;
			uint32_t i = (r - R_NONPRIV) / 4;
			if (!slotMayOpen(i, a)) violate("FORCE_TO_NONPRIV opens register %x to clients in slot %u", a, i);
		}
		tableWrite(r, v);
		for (auto &x : slots())
			if (x.first == r) { counts["mmio-context-register"]++; break; }   // H.9 says by commands, F.L6 by MMIO
		setReg(r, v);
	}

	void setPte(uint32_t i, uint64_t v) {
		if (ggtt[i] & 1) { auto p = pages.find(ggtt[i] & 0x7ffffff000ull); if (p != pages.end() && p->second.gttRefs) p->second.gttRefs--; }
		ggtt[i] = v;
		if (v & 1) { auto p = pages.find(v & 0x7ffffff000ull); if (p != pages.end()) p->second.gttRefs++; }
	}
	void wrPte(uint32_t i, uint64_t v) {
		tick(200);
		pteWrites++;
		if (allOnes) return;
		if (i >= entries) { violate("global entry %u beyond the table of %u", i, entries); return; }
		if (i < cfg.border) { violate("global entry %u belongs to the display", i); return; }
		if (v & 1) {
			if (v >> 39) violate("global entry has address bits above 38");
			if (!alive(v & 0x7ffffff000ull)) violate("global entry %u points to memory that isn't there", i);
		}
		setPte(i, v);
	}

	// ---- memory of the host ----
	bool refuse() { bool r = allocCalls++ == failAt; if (r) failed++; return r; }
	bool alloc(uint32_t n, G9Mem *out) {
		if (refuse() || !n || n > 4096) return false;
		Alloc a{ aligned_alloc(PAGE, (size_t)n * PAGE), (uint64_t *)malloc(n * sizeof(uint64_t)), n };
		memset(a.cpu, 0, (size_t)n * PAGE);
		for (uint32_t i = 0; i < n; i++) {
			a.bus[i] = newBus();
			Page &p = pages[a.bus[i]];
			p.host = (uint8_t *)a.cpu + i * PAGE;
			p.alive = p.driver = true;
		}
		allocs[a.cpu] = a;
		*out = { a.cpu, a.bus, n, a.cpu };
		return true;
	}
	// SPEC 4, 6: nothing may be given back that the chip, a TLB or a context still points to
	void freeMem(G9Mem *m) {
		auto i = allocs.find(m->handle);
		if (i == allocs.end()) { violate("DMA memory freed that isn't allocated"); return; }
		for (uint32_t k = 0; k < i->second.pages; k++) {
			uint64_t bus = i->second.bus[k];
			Page &p = pages[bus];
			if (p.gttRefs) violate("memory given back that the global table points to");
			for (auto &e : tlb)
				if (e.second.bus == bus) violate("memory given back that the TLB points to");
			if (walkCache.count(bus)) violate("page table given back that the walker may still hold");
			if (tlbRegOnly && tlbBusy) violate("memory given back while the TLB invalidation is still busy");
			if (switching && (std::count(switchPages.begin(), switchPages.end(), bus) || std::count(switchRing.begin(), switchRing.end(), bus)))
				violate("context memory given back while the engine is still switching it out");
			if (running && isTableOf(ring.root, 3, bus)) violate("page table of the context in hardware given back");
			if (p.structure && (allOnes || resetStuck) && running) violate("memory given back that a dead chip may still use");
			p.alive = false;
			p.host = nullptr;
			roots.erase(bus);
		}
		::free(i->second.cpu);
		::free(i->second.bus);
		allocs.erase(i);
	}
	void *heapAlloc(size_t n) {
		if (refuse()) return nullptr;
		void *p = calloc(1, n ? n : 1);
		heap[p] = n;
		return p;
	}
	void heapFree(void *p, size_t n) {
		auto i = heap.find(p);
		if (i == heap.end()) { violate("unheap of memory that isn't allocated"); return; }
		if (i->second != n) violate("unheap with size %zu, allocated %zu", n, i->second);
		heap.erase(i);
		::free(p);
	}

	static Chip &self(void *c) { return *(Chip *)c; }
	static uint32_t sRd(void *c, uint32_t r) { return self(c).rd(r); }
	static void sWr(void *c, uint32_t r, uint32_t v) { self(c).wr(r, v); }
	static uint64_t sRdPte(void *c, uint32_t i) {
		Chip &s = self(c);
		s.inIsrNot("a global table read");
		s.tick(200);
		s.regReads++;
		if (s.allOnes) return ~0ull;
		if (i >= s.entries) { s.violate("read of global entry %u beyond the table", i); return 0; }
		return s.ggtt[i];
	}
	static void sWrPte(void *c, uint32_t i, uint64_t v) { self(c).inIsrNot("a global table write"); self(c).wrPte(i, v); }
	static uint64_t sNow(void *c) { self(c).tick(100); return self(c).t; }
	static void sDelay(void *c, uint32_t us) { self(c).inIsrNot("a wait"); self(c).tick((uint64_t)us * 1000 + 1); }
	static void sBarrier(void *c) { self(c).barriers++; }
	static void sFlush(void *c, const void *, size_t) { self(c).counts["flush"]++; }
	static bool sAlloc(void *c, uint32_t n, G9Mem *m) { self(c).inIsrNot("an allocation"); return self(c).alloc(n, m); }
	static void sFree(void *c, G9Mem *m) { self(c).inIsrNot("a free"); self(c).freeMem(m); }
	static void *sHeap(void *c, size_t n) { self(c).inIsrNot("an allocation"); return self(c).heapAlloc(n); }
	static void sUnheap(void *c, void *p, size_t n) { self(c).inIsrNot("a free"); self(c).heapFree(p, n); }
	static void sLog(void *c, const char *fmt, ...) {
		Chip &s = self(c);
		s.inIsrNot("a log line");
		char b[256];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(b, sizeof b, fmt, ap);
		va_end(ap);
		s.lastLog = b;
		s.counts["log"]++;
		if (s.verbose) fprintf(stderr, "core: %s\n", b);
	}
};

// ---- commands for test batches and hand written rings ----
struct Cmds {
	std::vector<uint32_t> d;
	Cmds &dw(std::initializer_list<uint32_t> l) { d.insert(d.end(), l); return *this; }
	Cmds &noop() { return dw({ 0 }); }
	Cmds &end() { dw({ 0x05000000 }); if (d.size() & 1) noop(); return *this; }
	Cmds &store(uint64_t va, uint32_t v, bool global = false) {
		return dw({ 0x10000002u | (global ? 1u << 22 : 0), (uint32_t)va, (uint32_t)(va >> 32), v });
	}
	Cmds &lri(uint32_t r, uint32_t v) { return dw({ 0x11000001, r, v }); }
	Cmds &srm(uint32_t r, uint64_t va) { return dw({ 0x12000002, r, (uint32_t)va, (uint32_t)(va >> 32) }); }
	Cmds &waitFor(uint64_t va, uint32_t v) { return dw({ 0x0e00c002, v, (uint32_t)va, (uint32_t)(va >> 32) }); }     // poll, equal
	Cmds &start(uint64_t va, bool ppgtt = true) { return dw({ 0x18800001u | (ppgtt ? 1u << 8 : 0), (uint32_t)va, (uint32_t)(va >> 32) }); }
	Cmds &arb(bool on) { return dw({ 0x04000000u | on }); }
	Cmds &pipe(uint32_t flags, uint64_t a = 0, uint32_t v = 0) { return dw({ 0x7a000004, flags, (uint32_t)a, (uint32_t)(a >> 32), v, 0 }); }
};

}  // namespace g9sim
