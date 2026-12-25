// The proofs of g9_proof.h on a real chip: takes the graphics device 0000:00:02.0 through Linux's vfio (<linux/vfio.h>, type 1 IOMMU).
// Run by kit-real/gen9-test.sh as root on a live system; the report goes to standard output, every line written through at once, so that
// a frozen PC still leaves what happened before.
//
// What protects the PC: the IOMMU lets the chip reach our buffers and nothing else (no-IOMMU mode is refused); the global table is
// written only above what the firmware uses, and our part is put back; bus mastering is on only while the core runs; every wait has an
// end, the whole run 60 s.
//
// Build on Linux x86-64: g++ -std=c++17 -O2 -Wall -Wextra -static g9_vfio.cpp g9.cpp -o gen9-vfio
// SPDX-License-Identifier: MIT
#include "g9.h"
#include "g9_proof.h"
#include "g9_regs.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if !defined(__linux__) || !defined(__x86_64__)
int main() {
	puts("REFUSED this program needs Linux on a 64 bit Intel PC (x86-64)");
	return 2;
}
#else

#include <algorithm>
#include <csignal>
#include <dirent.h>
#include <emmintrin.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/utsname.h>
#include <ctime>
#include <unistd.h>
#include <vector>

using namespace g9r;

namespace {

#define DEVICE "0000:00:02.0"
const char *const SYSFS = "/sys/bus/pci/devices/" DEVICE;

constexpr uint32_t PAGE = 4096;
constexpr uint64_t BAR0_SIZE = 16u << 20;		// GTTMMADR: registers in the first 2 MB (skl-vol02c, GTTMMADR)
constexpr uint64_t REGISTERS = 2u << 20, GTT_AT = 8u << 20;	// the global table from 8 MB on (same page)
// PCI config (skl-vol02c p.528-529 command, p.759 graphics control)
constexpr uint32_t PCI_ID = 0x00, PCI_COMMAND = 0x04, PCI_REVISION = 0x08, PCI_GGC = 0x50;
constexpr uint16_t CMD_MEMORY = 1u << 1, CMD_MASTER = 1u << 2, CMD_NO_INTX = 1u << 10;
// The global table (skl-vol05 p.89): 8 bytes a page. The firmware's picture is read through it, by the display and by the CPU through
// the aperture, which is 256 MB unless the BIOS was set otherwise. We never go below that, whatever the entries say.
constexpr uint32_t FLOOR = (256u << 20) / PAGE;
constexpr uint32_t ROUND = (16u << 20) / PAGE;
constexpr uint32_t OURS = 8192;				// entries the core may write from the border on; it needs about 4000
constexpr uint32_t RING_REACH = (512u << 20) / PAGE;	// ring starts must lie below 512 MB (skl-vol02c p.781)
constexpr uint32_t FILLER = 1024;			// one page in this many entries is a filler, not a picture
constexpr uint64_t IOVA_FIRST = 1ull << 36;		// 64 GB: no address of the firmware's, so a fault there is ours
constexpr unsigned WATCHDOG_S = 60;

// ---- everything the way out needs, reachable from a signal handler

volatile uint8_t *bar;
int deviceFd = -1;
uint64_t configAt;
bool canReset, engineTouched;
uint16_t commandBefore;
bool commandRead;
uint32_t entries, border;
uint64_t saved[OURS];
uint32_t nsaved;
bool refusedWrite;
volatile sig_atomic_t leaving;

void say(const char *s) {		// one line, on the disk before the next step
	size_t n = strlen(s);
	while (n) {
		ssize_t w = write(1, s, n);
		if (w <= 0) return;
		s += w;
		n -= size_t(w);
	}
	if (write(1, "\n", 1) != 1) return;
	fsync(1);
}

void sayf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void sayf(const char *fmt, ...) {
	char s[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	say(s);
}

uint64_t nowNs() {
	timespec t{};
	clock_gettime(CLOCK_MONOTONIC, &t);
	return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}

uint32_t mmioRead(uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(bar + reg); }
void mmioWrite(uint32_t reg, uint32_t v) { *reinterpret_cast<volatile uint32_t *>(bar + reg) = v; }
uint64_t pteRead(uint32_t e) { return *reinterpret_cast<volatile uint64_t *>(bar + GTT_AT + 8ull * e); }
void pteWrite(uint32_t e, uint64_t v) { *reinterpret_cast<volatile uint64_t *>(bar + GTT_AT + 8ull * e) = v; }

bool waitBits(uint32_t reg, uint32_t mask, uint32_t want, unsigned ms) {
	uint64_t end = nowNs() + ms * 1000000ull;
	do {
		uint32_t v = mmioRead(reg);
		if (v != 0xFFFFFFFF && (v & mask) == want) return true;
	} while (nowNs() < end);
	return false;
}

uint16_t config16(uint32_t at) {
	uint16_t v = 0xFFFF;
	if (pread(deviceFd, &v, 2, off_t(configAt + at)) != 2) v = 0xFFFF;
	return v;
}
bool command(uint16_t v) { return pwrite(deviceFd, &v, 2, off_t(configAt + PCI_COMMAND)) == 2; }

// The render engine stopped and reset, as the core does it (FACTS L6), without relying on the core
void stopEngine() {
	for (uint32_t d = 0; d < 3; d++) mmioWrite(FW_REQ[d], FW_SET);
	for (uint32_t d = 0; d < 3; d++) waitBits(FW_ACK[d], 1, 1, 50);
	mmioWrite(MI_MODE, MI_MODE_STOP);
	waitBits(MI_MODE, MI_MODE_IDLE, MI_MODE_IDLE, 100);
	mmioWrite(RESET_CTRL, RESET_REQUEST);
	bool ready = waitBits(RESET_CTRL, RESET_READY, RESET_READY, 10);
	if (ready) {					// GDRST only for an engine that says it is ready (skl-vol02c p.766-767)
		mmioWrite(GDRST, GDRST_RENDER);
		waitBits(GDRST, GDRST_RENDER, 0, 10);
	}
	mmioWrite(RESET_CTRL, RESET_RELEASE);
	mmioWrite(MI_MODE, MI_MODE_STOP);
	for (uint32_t d = 0; d < 3; d++) mmioWrite(FW_REQ[d], FW_CLEAR);
	say(ready ? "note    way out: render engine stopped and reset" : "note    way out: the render engine did not get ready for a reset");
}

// Leaves the chip as harmless as it can be made. Only MMIO, pread/pwrite, ioctl and write: it also runs from signal handlers
void wayOut(bool engine) {
	if (leaving) return;
	leaving = 1;
	if (deviceFd < 0) return;
	if (bar && engine && engineTouched) stopEngine();
	if (commandRead) command(uint16_t(commandBefore & ~CMD_MASTER));
	if (bar && nsaved) {				// our part of the global table as it was found
		for (uint32_t i = 0; i < nsaved; i++) pteWrite(border + i, saved[i]);
		mmioWrite(GFX_FLSH_CNT, 1);
		(void)pteRead(border);
		nsaved = 0;
	}
	if (canReset && ioctl(deviceFd, VFIO_DEVICE_RESET) != 0) say("note    way out: the device reset failed");
}

void onSignal(int sig) {
	say(sig == SIGALRM ? "FAILED  watchdog: the run took over 60 s" :
	    sig == SIGSEGV || sig == SIGBUS ? "FAILED  the program crashed (memory access)" : "FAILED  stopped by a signal");
	wayOut(true);
	say("end     FAILED");
	_exit(1);
}

void installSignals() {
	struct sigaction a{};
	a.sa_handler = onSignal;
	sigfillset(&a.sa_mask);
	a.sa_flags = SA_RESETHAND;			// a second fault in the way out ends the process
	for (int s : {SIGALRM, SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) sigaction(s, &a, nullptr);
	signal(SIGPIPE, SIG_IGN);
	alarm(WATCHDOG_S);
}

[[noreturn]] void refuse(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
[[noreturn]] void refuse(const char *fmt, ...) {
	char s[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	sayf("REFUSED %s", s);
	wayOut(false);
	say("end     REFUSED");
	exit(2);
}

// ---- sysfs, read before anything is opened

std::string readText(const std::string &path) {
	char s[64] = {};
	int fd = open(path.c_str(), O_RDONLY);
	if (fd < 0) return "";
	ssize_t n = read(fd, s, sizeof(s) - 1);
	close(fd);
	while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == ' ')) n--;
	return n > 0 ? std::string(s, size_t(n)) : "";
}

// the last part of what a link points to, "" if there is none
std::string linkName(const std::string &path) {
	char s[512];
	ssize_t n = readlink(path.c_str(), s, sizeof(s) - 1);
	if (n <= 0) return "";
	s[n] = 0;
	const char *slash = strrchr(s, '/');
	return slash ? slash + 1 : s;
}

// returns the IOMMU group's number
std::string checkSystem() {
	utsname u{};
	if (uname(&u) != 0 || strcmp(u.machine, "x86_64")) refuse("this is not a 64 bit Intel system (x86-64)");
	std::string dev = SYSFS;
	std::string vendor = readText(dev + "/vendor"), device = readText(dev + "/device");
	if (vendor != "0x8086") refuse("no Intel graphics device at " DEVICE);
	if (!g9Probe(uint16_t(strtoul(device.c_str(), nullptr, 16)))) refuse("unknown chip %s: not in the core's table", device.c_str());
	std::string group = linkName(dev + "/iommu_group");
	if (group.empty()) refuse("no IOMMU group: is VT-d on in the BIOS, and intel_iommu=on on the kernel command line?");
	if (readText("/sys/module/vfio/parameters/enable_unsafe_noiommu_mode") == "Y" ||
	    readText("/sys/kernel/iommu_groups/" + group + "/name") == "vfio-noiommu")
		refuse("vfio is in no-IOMMU mode: the chip could reach all memory");
	std::string driver = linkName(dev + "/driver");
	if (driver != "vfio-pci") refuse("the chip is held by the driver '%s', not by vfio-pci", driver.empty() ? "(none)" : driver.c_str());
	std::string devices = dev + "/iommu_group/devices";
	DIR *d = opendir(devices.c_str());
	if (!d) refuse("the IOMMU group's devices can't be listed");
	while (dirent *e = readdir(d)) {
		if (e->d_name[0] == '.' || !strcmp(e->d_name, DEVICE)) continue;
		std::string other = linkName(devices + "/" + e->d_name + "/driver");
		if (!other.empty() && other != "vfio-pci") refuse("another device of the IOMMU group is in use by '%s'", other.c_str());
	}
	closedir(d);
	return group;
}

// ---- vfio

int containerFd = -1;

void openDevice(const std::string &group) {
	containerFd = open("/dev/vfio/vfio", O_RDWR);
	if (containerFd < 0) refuse("/dev/vfio/vfio can't be opened");
	if (ioctl(containerFd, VFIO_GET_API_VERSION) != VFIO_API_VERSION) refuse("unknown vfio version");
	if (ioctl(containerFd, VFIO_CHECK_EXTENSION, VFIO_TYPE1v2_IOMMU) != 1) refuse("vfio has no type 1 IOMMU");
	int g = open(("/dev/vfio/" + group).c_str(), O_RDWR);
	if (g < 0) refuse("/dev/vfio/%s can't be opened (in use, or no-IOMMU)", group.c_str());
	vfio_group_status st{};
	st.argsz = sizeof(st);
	if (ioctl(g, VFIO_GROUP_GET_STATUS, &st) != 0 || !(st.flags & VFIO_GROUP_FLAGS_VIABLE))
		refuse("the IOMMU group is not free: other devices in it are in use");
	if (ioctl(g, VFIO_GROUP_SET_CONTAINER, &containerFd) != 0) refuse("the group can't join the container");
	if (ioctl(containerFd, VFIO_SET_IOMMU, VFIO_TYPE1v2_IOMMU) != 0) refuse("the type 1 IOMMU can't be set");
	deviceFd = ioctl(g, VFIO_GROUP_GET_DEVICE_FD, DEVICE);
	if (deviceFd < 0) refuse("vfio does not hand out the device");
}

vfio_region_info region(uint32_t index) {
	vfio_region_info r{};
	r.argsz = sizeof(r);
	r.index = index;
	if (ioctl(deviceFd, VFIO_DEVICE_GET_REGION_INFO, &r) != 0) r.size = 0;
	return r;
}

// ---- G9Ops

uint64_t iovaNext = IOVA_FIRST;

uint32_t opRd(void *, uint32_t reg) { return reg < REGISTERS ? mmioRead(reg) : 0xFFFFFFFF; }
void opWr(void *, uint32_t reg, uint32_t v) {
	if (reg < REGISTERS) mmioWrite(reg, v);
}
uint64_t opRdPte(void *, uint32_t e) { return e < entries ? pteRead(e) : 0; }
// the last guard before the firmware's picture: nothing outside our part is written, whatever the core asks
void opWrPte(void *, uint32_t e, uint64_t v) {
	if (e >= border && e - border < nsaved) pteWrite(e, v);
	else if (!refusedWrite) {
		refusedWrite = true;
		sayf("FAILED  the core wanted to write global entry %u, outside %u to %u: refused", e, border, border + nsaved - 1);
	}
}
uint64_t opNow(void *) { return nowNs(); }
void opDelay(void *, uint32_t us) {
	if (us > 1000) {
		timespec t{time_t(us / 1000000), long(us % 1000000) * 1000};
		nanosleep(&t, nullptr);
		return;
	}
	// sleeping would take far longer than asked, and the core counts its waits in these steps
	for (uint64_t end = nowNs() + us * 1000ull; nowNs() < end;) _mm_pause();
}
void opBarrier(void *) { _mm_mfence(); }
void opFlush(void *, const void *p, size_t n) {
	_mm_mfence();
	for (uintptr_t a = uintptr_t(p) & ~uintptr_t(63); a < uintptr_t(p) + n; a += 64) _mm_clflush(reinterpret_cast<const void *>(a));
	_mm_mfence();
}
bool opAlloc(void *, uint32_t pages, G9Mem *out) {
	size_t bytes = size_t(pages) * PAGE;
	uint64_t *bus = static_cast<uint64_t *>(calloc(pages, sizeof(uint64_t)));
	void *cpu = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
	if (!bus || cpu == MAP_FAILED) {
		free(bus);
		if (cpu != MAP_FAILED) munmap(cpu, bytes);
		return false;
	}
	madvise(cpu, bytes, MADV_DONTFORK);
	vfio_iommu_type1_dma_map m{};
	m.argsz = sizeof(m);
	m.flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE;
	m.vaddr = uintptr_t(cpu);
	m.iova = iovaNext;
	m.size = bytes;
	if (ioctl(containerFd, VFIO_IOMMU_MAP_DMA, &m) != 0) {
		free(bus);
		munmap(cpu, bytes);
		return false;
	}
	for (uint32_t i = 0; i < pages; i++) bus[i] = iovaNext + uint64_t(i) * PAGE;
	iovaNext += bytes + PAGE;		// a hole behind each, and no address is used twice: a stale access faults
	*out = {cpu, bus, pages, nullptr};
	return true;
}
void opFree(void *, G9Mem *m) {
	vfio_iommu_type1_dma_unmap u{};
	u.argsz = sizeof(u);
	u.iova = m->bus[0];
	u.size = size_t(m->pages) * PAGE;
	// if the IOMMU keeps the mapping, the memory is not handed back to the system while the chip may reach it
	if (ioctl(containerFd, VFIO_IOMMU_UNMAP_DMA, &u) == 0) munmap(m->cpu, size_t(m->pages) * PAGE);
	free(m->bus);
}
void *opHeap(void *, size_t n) { return calloc(1, n); }
void opUnheap(void *, void *p, size_t) { free(p); }
void opLog(void *, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void opLog(void *, const char *fmt, ...) {
	char s[240];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	s[strcspn(s, "\n")] = 0;
	sayf("note    core: %s", s);
}
void outLine(void *, const char *s) { say(s); }

// ---- the global table

// Where our part begins: behind the last entry the firmware uses, and never below FLOOR. A filler (one page named by very many entries,
// as a firmware may fill what it does not need) doesn't count; a picture names every page once.
void chooseBorder() {
	std::vector<uint64_t> table(entries), present;		// read once: each read is a trip to the chip
	for (uint32_t i = 0; i < entries; i++) {
		table[i] = pteRead(i);
		if (table[i] == ~0ull) refuse("the global table reads all ones: the chip does not answer");
		if (table[i] & PTE_PRESENT) present.push_back(table[i]);
	}
	std::sort(present.begin(), present.end());
	std::vector<uint64_t> fillers;
	for (size_t i = 0, j = 0; i < present.size(); i = j) {
		while (j < present.size() && present[j] == present[i]) j++;
		if (j - i >= FILLER) fillers.push_back(present[i]);
	}
	uint32_t used = 0, pictures = 0, filled = 0;
	for (uint32_t i = 0; i < entries; i++) {
		if (!(table[i] & PTE_PRESENT)) continue;
		if (std::binary_search(fillers.begin(), fillers.end(), table[i])) filled++;
		else {
			pictures++;
			used = i + 1;
		}
	}
	border = (std::max(used, FLOOR) + ROUND - 1) / ROUND * ROUND;
	sayf("note    global table: %u entries; present: %u (and %u filler), the highest at %u", entries, pictures, filled, used ? used - 1 : 0);
	sayf("note    our part of it begins at entry %u (%u MB); nothing below is written", border, border / 256);
	if (uint64_t(border) + OURS > entries || uint64_t(border) + OURS > RING_REACH)
		refuse("the firmware uses too much of the global table: no safe place for ours");
}

}

int main(int argc, char **argv) {
	if (argc == 3 && !strcmp(argv[1], "--known")) {		// for the script: no hardware access
		const G9Chip *c = g9Probe(uint16_t(strtoul(argv[2], nullptr, 16)));
		if (!c) return 1;
		puts(c->name);
		return 0;
	}
	if (argc != 1) {
		puts("usage: gen9-vfio [--known <device id>]");
		return 2;
	}
	std::string group = checkSystem();
	installSignals();
	openDevice(group);

	vfio_device_info info{};
	info.argsz = sizeof(info);
	if (ioctl(deviceFd, VFIO_DEVICE_GET_INFO, &info) != 0 || !(info.flags & VFIO_DEVICE_FLAGS_PCI)) refuse("not a PCI device");
	canReset = info.flags & VFIO_DEVICE_FLAGS_RESET;
	vfio_region_info cfgRegion = region(VFIO_PCI_CONFIG_REGION_INDEX), bar0 = region(VFIO_PCI_BAR0_REGION_INDEX);
	if (cfgRegion.size < 256) refuse("no PCI config space");
	configAt = cfgRegion.offset;
	commandBefore = config16(PCI_COMMAND);
	if (commandBefore == 0xFFFF) refuse("the PCI config space does not answer");
	commandRead = true;
	// no bus mastering and no interrupt line until the core runs
	if (!command(uint16_t((commandBefore | CMD_MEMORY | CMD_NO_INTX) & ~CMD_MASTER))) refuse("the PCI command word can't be written");

	G9Config cfg{};
	cfg.device = config16(PCI_ID + 2);
	cfg.revision = uint8_t(config16(PCI_REVISION) & 0xFF);
	uint16_t ggc = config16(PCI_GGC);
	const G9Chip *chip = g9Probe(cfg.device);
	if (config16(PCI_ID) != 0x8086 || !chip) refuse("the PCI config space names another chip");
	entries = cfg.entries = g9Entries(ggc);
	if (ggc == 0xFFFF || !entries) refuse("the graphics control word %04x names no global table", ggc);
	if (!(bar0.flags & VFIO_REGION_INFO_FLAG_MMAP) || bar0.size < BAR0_SIZE || GTT_AT + 8ull * entries > bar0.size)
		refuse("BAR 0 can't be mapped or is too small for the global table");
	void *m = mmap(nullptr, size_t(bar0.size), PROT_READ | PROT_WRITE, MAP_SHARED, deviceFd, off_t(bar0.offset));
	if (m == MAP_FAILED) refuse("BAR 0 can't be mapped");
	bar = static_cast<volatile uint8_t *>(m);

	sayf("note    chip %04x (%s), PCI revision %u, graphics control %04x", cfg.device, chip->name, cfg.revision, ggc);
	sayf("note    device reset offered: %s; aperture %llu MB", canReset ? "yes" : "no",
	     static_cast<unsigned long long>(region(VFIO_PCI_BAR2_REGION_INDEX).size >> 20));
	chooseBorder();
	cfg.border = border;

	// one page mapped and taken back: better to find out now that the IOMMU does not take our addresses
	G9Mem probe{};
	if (!opAlloc(nullptr, 1, &probe)) refuse("the IOMMU does not map memory at %llx", static_cast<unsigned long long>(IOVA_FIRST));
	opFree(nullptr, &probe);
	sayf("note    our DMA addresses begin at %llx: a DMAR fault far below is the display reading the firmware's picture",
	     static_cast<unsigned long long>(IOVA_FIRST));

	for (uint32_t i = 0; i < OURS; i++) saved[i] = pteRead(border + i);
	nsaved = OURS;

	G9Ops ops = {nullptr, opRd, opWr, opRdPte, opWrPte, opNow, opDelay, opBarrier, opFlush, opAlloc, opFree, opHeap, opUnheap, opLog};
	if (!command(uint16_t(commandBefore | CMD_MEMORY | CMD_MASTER | CMD_NO_INTX))) refuse("bus mastering can't be turned on");
	engineTouched = true;
	uint64_t t = nowNs();
	bool good = g9proof::run(ops, cfg, {nullptr, outLine}) && !refusedWrite;
	sayf("note    the proofs took %llu ms", static_cast<unsigned long long>((nowNs() - t) / 1000000));
	alarm(10);		// the way out has its own waits, all bounded
	wayOut(!good);		// after a clean run the core has already stopped the engine itself
	sayf("end     %s", good ? "ALL PASSED" : "FAILED");
	return good ? 0 : 1;
}

#endif
