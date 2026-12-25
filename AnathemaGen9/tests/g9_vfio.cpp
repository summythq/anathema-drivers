// g9 on a real chip, from Linux and without a driver in any kernel: the chip is handed to this program through vfio, whose IOMMU lets it
// reach only the memory that is allocated here. Linux's own graphics driver has to be off the chip, so the screen on it goes dark:
// work over ssh or from a second graphics card. It changes nothing that outlives a restart.
//   c++ -std=gnu++17 -O2 -Wall g9_vfio.cpp ../g9.cpp -o g9_vfio
//   ./g9_vfio 0000:00:02.0            only looks: which chip, is it ready
//   sudo ./g9_vfio 0000:00:02.0 run [ROUNDS]
// README.md says how the chip is handed over and back. Uses Linux's <linux/vfio.h>, its interface for programs.
// SPDX-License-Identifier: MIT
#include "../g9_proof.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <map>
#include <stdarg.h>
#include <stdlib.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static void die(const char *f, ...) { va_list a; va_start(a, f); fputs("g9_vfio: ", stderr); vfprintf(stderr, f, a); fputs("\n", stderr); va_end(a); exit(2); }
static std::string text(const std::string &p) { FILE *f = fopen(p.c_str(), "r"); char b[64] = ""; if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); } return b; }
static unsigned long hex(const std::string &p) { return strtoul(text(p).c_str(), nullptr, 16); }
static std::string linkEnd(const std::string &p) { char b[256]; const ssize_t n = readlink(p.c_str(), b, sizeof b - 1); if (n <= 0) return ""; b[n] = 0; const char *s = strrchr(b, '/'); return s ? s + 1 : b; }

struct Chip {
	int container = -1, group = -1, dev = -1;
	volatile uint8_t *bar = nullptr; uint64_t barSize = 0, aperture = 0, config = 0;
	uint64_t next = 0x100000000ull, top = 1ull << 39;       // addresses the chip is given: above 4 GB, below what its page tables can name
	std::map<uint64_t, std::pair<void *, uint64_t>> live;   // by address
	uint32_t cfg(uint32_t at, uint32_t n) { uint32_t v = 0; if (pread(dev, &v, n, (off_t)(config + at)) != (ssize_t)n) die("config space at %x: %s", at, strerror(errno)); return v; }
};
static uint64_t region(Chip &c, uint32_t index, uint64_t *size)
{
	vfio_region_info r = {}; r.argsz = sizeof r; r.index = index;
	if (ioctl(c.dev, VFIO_DEVICE_GET_REGION_INFO, &r)) die("region %u: %s", index, strerror(errno));
	*size = r.size; return r.offset;
}
static bool allocPages(void *ctx, uint32_t pages, G9Mem *m)
{
	Chip &c = *(Chip *)ctx; const uint64_t n = (uint64_t)pages << 12;
	void *p = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
	if (p == MAP_FAILED) return false;
	if (c.next + n > c.top) { munmap(p, n); return false; }
	m->bus = new uint64_t[pages]; m->cpu = p; m->pages = pages; m->handle = nullptr;
	// page by page and backwards: memory is never in one piece for a kernel either, and an address of an old page never comes again
	for (uint32_t i = 0; i < pages; i++) {
		vfio_iommu_type1_dma_map d = {}; d.argsz = sizeof d; d.flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE;
		d.vaddr = (uint64_t)p + ((uint64_t)i << 12); d.iova = m->bus[i] = c.next + ((uint64_t)(pages - 1 - i) << 12); d.size = 4096;
		if (ioctl(c.container, VFIO_IOMMU_MAP_DMA, &d)) {
			fprintf(stderr, "g9_vfio: memory for the chip: %s\n", strerror(errno));
			while (i--) { vfio_iommu_type1_dma_unmap u = {}; u.argsz = sizeof u; u.iova = m->bus[i]; u.size = 4096; ioctl(c.container, VFIO_IOMMU_UNMAP_DMA, &u); }
			delete[] m->bus; munmap(p, n); memset(m, 0, sizeof *m); return false;
		}
	}
	c.live[c.next] = {p, n}; c.next += n;
	return true;
}
static void freePages(void *ctx, G9Mem *m)                      // from here on the IOMMU stops the chip if it still uses them, and Linux's log says so
{
	Chip &c = *(Chip *)ctx; const uint64_t at = m->bus[m->pages - 1], n = (uint64_t)m->pages << 12;
	for (uint32_t i = 0; i < m->pages; i++) {
		vfio_iommu_type1_dma_unmap u = {}; u.argsz = sizeof u; u.iova = m->bus[i]; u.size = 4096;
		if (ioctl(c.container, VFIO_IOMMU_UNMAP_DMA, &u)) die("unmap: %s", strerror(errno));
	}
	c.live.erase(at); munmap(m->cpu, n); delete[] m->bus; memset(m, 0, sizeof *m);
}
static void say(void *, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void say(void *, const char *f, ...) { va_list a; va_start(a, f); fputs("  g9: ", stdout); vprintf(f, a); puts(""); va_end(a); }
static uint64_t nowNs(void *) { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	if (argc < 2) die("which chip? ./g9_vfio 0000:00:02.0 [run [ROUNDS]]");
	const std::string addr = argv[1], sys = "/sys/bus/pci/devices/" + addr;
	const bool run = argc > 2 && !strcmp(argv[2], "run"); const int rounds = argc > 3 ? atoi(argv[3]) : 1;
	if (argc > 2 && !run) die("the second word can only be \"run\"");
	if (rounds < 1) die("how many rounds?");
	const uint16_t vendor = (uint16_t)hex(sys + "/vendor"), device = (uint16_t)hex(sys + "/device"); const uint8_t rev = (uint8_t)hex(sys + "/revision");
	if (vendor != 0x8086 || hex(sys + "/class") >> 16 != 3) die("%s isn't Intel graphics", addr.c_str());
	const G9Chip *chip = g9Probe(device);
	const std::string driver = linkEnd(sys + "/driver"), group = linkEnd(sys + "/iommu_group");
	printf("%s: 8086:%04x revision %02x, %s; driver: %s; IOMMU group: %s\n", addr.c_str(), device, rev, chip ? chip->name : "not a chip g9 knows", driver.empty() ? "none" : driver.c_str(), group.empty() ? "none" : group.c_str());
	if (!chip) die("hands off");
	if (group.empty()) die("no IOMMU: switch VT-d on in the BIOS and start Linux with intel_iommu=on");
	if (driver != "vfio-pci") { printf("not ready: it has to belong to vfio-pci first (README.md)\n"); return run ? 2 : 0; }
	if (!run) { printf("ready: add \"run\"\n"); return 0; }

	static Chip c;
	if ((c.container = open("/dev/vfio/vfio", O_RDWR | O_CLOEXEC)) < 0) die("/dev/vfio/vfio: %s", strerror(errno));
	if (ioctl(c.container, VFIO_GET_API_VERSION) != VFIO_API_VERSION || !ioctl(c.container, VFIO_CHECK_EXTENSION, VFIO_TYPE1v2_IOMMU)) die("this vfio is another one than ours");
	if ((c.group = open(("/dev/vfio/" + group).c_str(), O_RDWR | O_CLOEXEC)) < 0) die("/dev/vfio/%s: %s", group.c_str(), strerror(errno));
	vfio_group_status st = {}; st.argsz = sizeof st;
	if (ioctl(c.group, VFIO_GROUP_GET_STATUS, &st) || !(st.flags & VFIO_GROUP_FLAGS_VIABLE)) die("another device in its IOMMU group still has a driver");
	if (ioctl(c.group, VFIO_GROUP_SET_CONTAINER, &c.container) || ioctl(c.container, VFIO_SET_IOMMU, VFIO_TYPE1v2_IOMMU)) die("the IOMMU: %s (Linux's log says more)", strerror(errno));
	if ((c.dev = ioctl(c.group, VFIO_GROUP_GET_DEVICE_FD, addr.c_str())) < 0) die("the chip: %s", strerror(errno));
	uint64_t n; c.config = region(c, VFIO_PCI_CONFIG_REGION_INDEX, &n);
	const uint64_t off = region(c, VFIO_PCI_BAR0_REGION_INDEX, &c.barSize); region(c, VFIO_PCI_BAR2_REGION_INDEX, &c.aperture);
	if (c.barSize < 16u << 20 || !c.aperture) die("BAR 0 has %llu bytes, BAR 2 %llu", (unsigned long long)c.barSize, (unsigned long long)c.aperture);
	uint16_t cmd = (uint16_t)c.cfg(4, 2) | 6;               // memory and DMA on
	if (pwrite(c.dev, &cmd, 2, (off_t)(c.config + 4)) != 2) die("the command register: %s", strerror(errno));
	void *bar = mmap(nullptr, 16u << 20, PROT_READ | PROT_WRITE, MAP_SHARED, c.dev, (off_t)off);
	if (bar == MAP_FAILED) die("BAR 0: %s", strerror(errno));
	c.bar = (volatile uint8_t *)bar;

	static g9proof::Proof p; p.line = [](void *, const char *l) { puts(l); }; memset((void *)&p.o, 0, sizeof p.o); p.o.ctx = &c; p.hangNs = 300000000;
	p.o.rd = [](void *x, uint32_t r) { return *(volatile uint32_t *)(((Chip *)x)->bar + r); };
	p.o.wr = [](void *x, uint32_t r, uint32_t v) { *(volatile uint32_t *)(((Chip *)x)->bar + r) = v; };
	p.o.rdPte = [](void *x, uint32_t e) { return *(volatile uint64_t *)(((Chip *)x)->bar + (8u << 20) + (uint64_t)e * 8); };
	p.o.wrPte = [](void *x, uint32_t e, uint64_t v) { *(volatile uint64_t *)(((Chip *)x)->bar + (8u << 20) + (uint64_t)e * 8) = v; };
	p.o.now = nowNs;
	p.o.delay = [](void *x, uint32_t us) { if (us >= 200) usleep(us); else for (const uint64_t t = nowNs(x); nowNs(x) - t < us * 1000ull;) __builtin_ia32_pause(); };
	p.o.alloc = allocPages; p.o.free = freePages; p.o.log = say;
	p.o.heap = [](void *, size_t z) { return calloc(1, z); };
	p.o.unheap = [](void *, void *q, size_t) { free(q); };
	const uint16_t gmch = (uint16_t)c.cfg(0x50, 2);
	p.cfg = {device, rev, g9GgttEntries(gmch), (uint32_t)(c.aperture >> 12)};
	printf("global table: %u entries (GMCH_CTL %04x), ours start above %u\n", p.cfg.ggttEntries, gmch, p.cfg.border);
	if (p.cfg.border + 65536 > p.cfg.ggttEntries) die("the global table has no room above the aperture");
	const int r = p.run(rounds);
	printf("memory not given back: %zu pieces\n", c.live.size());
	return r;
}
