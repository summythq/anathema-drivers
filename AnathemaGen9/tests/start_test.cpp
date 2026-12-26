// The safe start (start_record.h): every sequence of events, with a power cut between any two steps, against the promise of SPEC D6;
// every single-byte corruption of the note; two builds. The search keeps a second, independent account of what happened (World's
// "saw" fields) and compares the machine with it. It runs until no new state turns up, so its depth is not a limit.
// SPDX-License-Identifier: MIT
#include "start_record.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

using namespace g9start;

namespace {

constexpr size_t SIZE = sizeof(Note);
const char *BUILDS[2] = {"aaaaaaaaaaaaaaaa", "bbbbbbbbbbbbbbbb"};

int failed, checks;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("FAIL  line %d: %s\n", __LINE__, #x); } } while (0)

// what a disk or a waiting write holds: nothing, a note, or anything else
struct Block { uint8_t n; uint8_t b[SIZE]; };

Block blockOf(const Note &n)
{
	Block k{};
	Note v = n;
	v.boots = 0;			// only counts upwards, and nothing is decided by it
	k.n = SIZE;
	encode(v, k.b);
	return k;
}
Block garbage()
{
	Block k{};
	k.n = SIZE;
	memset(k.b, 0xFF, SIZE);
	return k;
}
// a write that stopped after `got` bytes
Block torn(const Block &old, const Block &now, size_t got)
{
	Block k = old;
	memcpy(k.b, now.b, got);
	if (k.n < got) k.n = (uint8_t)got;
	Note v;
	return decode(k.b, k.n, &v) ? k : garbage();
}

struct World {
	Machine m;
	Block disk, wait[2];
	uint8_t waiting, up, down, build, mode;
	// this start, as an onlooker saw it
	uint8_t touched, proved, over, offered, rooted, bad, earned, asked, picture, everAsked, hadPicture, asleep, deaths, late, restarts, clean;
	uint32_t stay, noPicture, deathMs;
	// across starts
	uint8_t mustNot, mustBuild;	// the last start touched the chip and did not end well
	uint8_t fails, failBuild;	// such starts in a row, of one build, with no write torn since
};

enum Event {
	BOOT_A1, BOOT_A2, BOOT_A3, BOOT_B2, BOOT_B3, BOOT_UNREADABLE,
	LAND, WRITE_FAILS, WRITE_FAILS_TORN, CUT, CUT_TORN_1, CUT_TORN_24, CUT_TORN_47,
	PROOFS_PASS, PROOFS_FAIL, PASS_NO_SERVICE,
	ASKED, PICTURE, DIED, LOST, NO_VK, TICK_MINUTE, TICK_LONG, SHUTDOWN_, SLEEP, WAKE, EVENTS
};
const char *NAMES[] = {"boot A anxgen9=1", "boot A anxgen9=2", "boot A anxgen9=3", "boot B anxgen9=2", "boot B anxgen9=3",
	"boot, note unreadable", "write lands", "write fails", "write fails torn", "power cut", "cut, 1 byte written",
	"cut, 24 bytes written", "cut, 47 bytes written", "proofs pass", "proofs fail", "proofs pass, no service", "asked", "picture",
	"window server dies", "chip lost", "no Vulkan", "1 minute", "10 minutes", "shutdown", "sleep", "wake"};

const char *broken;
#define MUST(x) do { if (!(x) && !broken) broken = #x; } while (0)

// what the kext does with the actions, and what must hold when it does
void perform(World &w, uint32_t a)
{
	if (a & WRITE) {
		if (w.waiting == 2) w.wait[1] = blockOf(w.m.note);	// a later one replaces one still waiting
		else w.wait[w.waiting++] = blockOf(w.m.note);
	}
	if (a & TOUCH) {		// the first register write comes after this
		Note d;
		MUST(!w.touched);
		MUST(w.disk.n == SIZE && decode(w.disk.b, w.disk.n, &d) && d.state == TRYING);
		MUST(!memcmp(d.build, BUILDS[w.build], BUILD));
		w.touched = 1;
	}
	if (a & OFFER) {
		MUST(w.touched && w.proved && !w.offered && w.mode == 3);
		w.offered = 1;
	}
	if (a & RESTART) w.restarts++;
}

void becameBad(World &w, uint32_t a)
{
	if (w.offered) MUST(a & TAKE);
	if (w.asked) MUST(a & RESTART);
	w.bad = 1;
	w.asked = w.picture = 0;
}

bool usable(const World &w) { return w.up && !w.down && w.offered && !w.bad; }
bool inUse(const World &w) { return w.up && !w.down && (w.offered || w.rooted) && !w.bad; }

void endOfStart(World &w)
{
	// well: the proofs ended with the chip not to be used, its use stayed, or the PC went down properly with nothing against it
	const bool strong = w.touched && !w.over && !w.earned && !(w.clean && w.proved && !w.bad && (!w.everAsked || w.hadPicture));
	w.mustNot = strong;
	w.mustBuild = w.build;
	if (strong) {
		if (w.failBuild != w.build) w.fails = 0;
		w.failBuild = w.build;
		if (w.fails < 3) w.fails++;
	} else if (w.touched && (w.earned || w.over)) {
		w.fails = 0;
	}
	w.up = w.down = w.waiting = w.mode = 0;
	w.touched = w.proved = w.over = w.offered = w.rooted = 0;
	w.bad = w.earned = w.asked = w.picture = w.everAsked = w.hadPicture = w.asleep = w.deaths = w.late = 0;
	w.restarts = w.clean = 0;
	w.stay = w.noPicture = w.deathMs = 0;
	memset(&w.m, 0, sizeof(w.m));
	memset(w.wait, 0, sizeof(w.wait));
}

void popWrite(World &w)
{
	w.wait[0] = w.wait[1];
	memset(&w.wait[1], 0, sizeof(w.wait[1]));
	w.waiting--;
}

uint32_t capped(uint32_t v, uint32_t add, uint32_t cap) { return v + add > cap ? cap : v + add; }

// false: the event can't happen here
bool step(World &w, int e)
{
	const bool boots = e <= BOOT_UNREADABLE;
	if (boots != !w.up) return false;
	const bool wasBad = w.bad;
	if (boots) {
		w.up = 1;
		w.build = e == BOOT_B2 || e == BOOT_B3;
		w.mode = e == BOOT_A1 ? 1 : e == BOOT_A2 || e == BOOT_B2 ? 2 : 3;
		const bool retry = w.mode != 3;
		const uint32_t a = g9start::boot(&w.m, e == BOOT_UNREADABLE ? READ_FAILED : READ_OK, w.disk.b, w.disk.n,
		                                 BUILDS[w.build], retry);
		if (e == BOOT_UNREADABLE) MUST(w.m.phase == OFF && !a);
		MUST(!(a & TOUCH));
		// the promise: a start after one that did not end well leaves the chip alone, and after two the build stays off it
		if (w.mustNot && w.mustBuild == w.build) MUST(w.m.phase == OFF);
		if (w.fails >= GIVE_UP && w.failBuild == w.build) MUST(w.m.phase == OFF);
		if (w.fails && w.failBuild != w.build && (a & WRITE)) w.fails = 0;	// the note is the other build's now
		// and the chip is not left alone without cause
		Note d;
		if (e != BOOT_UNREADABLE) {
			if (!w.disk.n) MUST(w.m.phase == ARMING);
			if (decode(w.disk.b, w.disk.n, &d)) {
				if (memcmp(d.build, BUILDS[w.build], BUILD)) MUST(w.m.phase == ARMING);
				else if (d.state == SETTLED) MUST((w.m.phase == ARMING) == (d.failures < GIVE_UP));
				else if (d.state == REFUSED) MUST((w.m.phase == ARMING) == retry);
				else MUST(w.m.phase == OFF);
			}
		}
		perform(w, a);
		return true;
	}
	switch (e) {
	case LAND: case WRITE_FAILS: case WRITE_FAILS_TORN: {
		if (!w.waiting) return false;
		if (e == LAND) w.disk = w.wait[0];
		if (e == WRITE_FAILS_TORN) w.disk = torn(w.disk, w.wait[0], 24), w.fails = 0;
		popWrite(w);
		// the kext hears of the newest write only
		if (!w.waiting && !w.down) perform(w, written(&w.m, e == LAND));
		break;
	}
	case CUT_TORN_1: case CUT_TORN_24: case CUT_TORN_47:
		if (!w.waiting) return false;
		w.disk = torn(w.disk, w.wait[0], e == CUT_TORN_1 ? 1 : e == CUT_TORN_24 ? 24 : 47);
		endOfStart(w);
		w.fails = 0;
		break;
	case CUT: endOfStart(w); break;
	default: {
		if (w.down) return false;
		switch (e) {
		case PROOFS_PASS: case PROOFS_FAIL: case PASS_NO_SERVICE: {
			if (!w.touched || w.proved) return false;
			w.proved = 1;
			uint32_t a;
			if (e == PROOFS_FAIL) a = proofsFailed(&w.m), w.over = 1;
			else if (e == PASS_NO_SERVICE || w.mode == 1) a = passed(&w.m, USE_NONE), w.over = 1;
			else a = passed(&w.m, w.mode == 3 ? USE_DESKTOP : USE_ROOT), w.rooted = w.mode == 2;
			if (w.mode == 3 && !w.over) MUST(a & OFFER);
			perform(w, a);
			break;
		}
		case ASKED: {
			const bool late = w.offered && w.bad && !w.late;
			const uint32_t a = asked(&w.m);
			MUST(!!(a & RESTART) == late);
			if (late) w.late = 1;
			if (usable(w) && !w.asked) w.asked = w.everAsked = 1, w.picture = 0, w.noPicture = 0;
			perform(w, a);
			break;
		}
		case PICTURE:
			if (usable(w) && w.asked && !w.picture) w.picture = w.hadPicture = 1, w.stay = 0;
			perform(w, picture(&w.m));
			break;
		case DIED: {
			const uint32_t a = died(&w.m);
			if (usable(w) && w.asked) {
				w.asked = w.picture = 0;
				if (!w.deaths || w.deathMs >= DEATH_WINDOW_MS) w.deaths = 1, w.deathMs = 0;
				else w.deaths++;
				if (w.deaths >= 3) becameBad(w, a);
			}
			perform(w, a);
			break;
		}
		case LOST: {
			const bool was = inUse(w);
			const uint32_t a = lost(&w.m);
			if (was) becameBad(w, a);
			perform(w, a);
			break;
		}
		case NO_VK: {
			const bool was = usable(w);
			const uint32_t a = noVulkan(&w.m);
			MUST(!(a & RESTART));
			if (was) {
				MUST(a & TAKE);
				w.bad = w.late = 1;		// and nobody is restarted for it later either
				w.asked = w.picture = 0;
			} else {
				MUST(!a);
			}
			perform(w, a);
			break;
		}
		case TICK_MINUTE: case TICK_LONG: {
			const uint32_t ms = e == TICK_MINUTE ? 60000 : 600000;
			const uint32_t a = tick(&w.m, ms);
			if (inUse(w) && !w.asleep) {
				if (w.deaths) w.deathMs = capped(w.deathMs, ms, DEATH_WINDOW_MS);
				if (w.asked && !w.picture) {
					w.noPicture = capped(w.noPicture, ms, 180000);
					if (w.noPicture >= 180000) becameBad(w, a);
				} else if ((w.asked || w.rooted) && !w.earned) {
					w.stay = capped(w.stay, ms, 120000);
					if (w.stay >= 120000) w.earned = 1;
				}
			}
			perform(w, a);
			break;
		}
		case SHUTDOWN_:
			w.clean = 1;
			w.down = 1;
			perform(w, shutdown(&w.m));
			break;
		case SLEEP: if (w.asleep) return false; w.asleep = 1; g9start::sleep(&w.m); break;
		case WAKE: if (!w.asleep) return false; w.asleep = 0; wake(&w.m); break;
		}
	}
	}
	if (!w.up) return true;
	// taken away just now: what is on the way to the disk (or there already) warns the next start
	if (w.bad && !wasBad) {
		const Block &newest = w.waiting ? w.wait[w.waiting - 1] : w.disk;
		Note d;
		MUST(decode(newest.b, newest.n, &d) && d.state == TRYING);
	}
	// at every moment
	MUST(mayOpen(&w.m) == usable(w));			// taken in time, and only then
	MUST((w.m.phase == GOOD) <= w.earned);
	MUST(w.restarts <= 2);
	// a power cut now: unless the proofs ended it, the use stayed or the PC is going down properly, the disk says "trying"
	if (w.touched && !w.over && !w.earned && !w.down) {
		Note d;
		MUST(decode(w.disk.b, w.disk.n, &d) && d.state == TRYING);
	}
	return true;
}

std::string key(const World &w)
{
	World v = w;
	v.m.note.boots = 0;
	return std::string(reinterpret_cast<const char *>(&v), sizeof(v));
}

void search()
{
	struct Seen { uint32_t from; uint8_t e; };
	std::vector<World> states;
	std::vector<Seen> seen;
	std::unordered_set<std::string> known;
	World first;
	memset(&first, 0, sizeof(first));
	states.push_back(first);
	seen.push_back({0, 0});
	known.insert(key(first));
	uint64_t steps = 0;
	size_t level = 1;
	int depth = 0;
	for (size_t i = 0; i < states.size() && i < 3000000; i++) {
		if (i == level) depth++, level = states.size();
		for (int e = 0; e < EVENTS; e++) {
			World w;
			memcpy(&w, &states[i], sizeof(w));
			broken = nullptr;
			if (!step(w, e)) continue;
			steps++;
			if (broken) {
				printf("FAIL  search: %s\n      after:", broken);
				std::vector<int> path{e};
				for (size_t k = i; k; k = seen[k].from) path.push_back(seen[k].e);
				for (size_t k = path.size(); k--;) printf(" %s%s", NAMES[path[k]], k ? "," : "\n");
				failed++;
				return;
			}
			if (known.insert(key(w)).second) {
				states.push_back(w);
				seen.push_back({(uint32_t)i, (uint8_t)e});
			}
		}
	}
	CHECK(states.size() < 3000000);		// closed: there is no state the search has not been through
	CHECK(states.size() > 1000);
	printf("ok  search: %zu states, %llu steps, closed at depth %d\n", states.size(), (unsigned long long)steps, depth);
}

// ---- by hand ----------------------------------------------------------------------------------------------------------
Block note(uint32_t state, uint32_t failures, int build)
{
	Machine m;
	boot(&m, READ_OK, nullptr, 0, BUILDS[build], false);
	m.note.state = state;
	m.note.failures = failures;
	return blockOf(m.note);
}

void corruption()
{
	int n = 0;
	for (uint32_t state : {SETTLED, TRYING, REFUSED})
		for (uint32_t failures : {0u, 1u, 2u})
			for (int build = 0; build < 2; build++) {
				const Block good = note(state, failures, build);
				Note d;
				CHECK(decode(good.b, SIZE, &d) && d.state == state && d.failures == failures);
				for (size_t at = 0; at < SIZE; at++)
					for (int x = 1; x < 256; x++, n++) {
						Block k = good;
						k.b[at] ^= (uint8_t)x;
						Machine m;
						const uint32_t a = boot(&m, READ_OK, k.b, SIZE, BUILDS[build], false);
						if (decode(k.b, SIZE, &d) || m.phase != OFF || m.why != DOUBT || a != WRITE ||
						    m.note.failures != 1 || m.note.state != SETTLED) {
							printf("FAIL  byte %zu changed by %02x is taken\n", at, x);
							failed++;
							return;
						}
					}
				uint8_t longer[SIZE + 1] = {};
				memcpy(longer, good.b, SIZE);
				for (size_t len = 1; len <= SIZE + 1; len++) {
					if (len == SIZE) continue;
					Machine m;
					boot(&m, READ_OK, longer, len, BUILDS[build], false);
					CHECK(m.phase == OFF && m.why == DOUBT);
				}
			}
	// a torn write of any note over any other: the old one, the new one or neither
	std::vector<Block> all{Block{}};
	for (uint32_t state : {SETTLED, TRYING, REFUSED})
		for (uint32_t failures : {0u, 1u, 2u})
			for (int build = 0; build < 2; build++) all.push_back(note(state, failures, build));
	for (const Block &old : all)
		for (size_t i = 1; i < all.size(); i++)
			for (size_t got = 0; got <= SIZE; got++) {
				const Block &now = all[i];
				Block k = old;
				memcpy(k.b, now.b, got);
				if (k.n < got) k.n = (uint8_t)got;
				Note d;
				if (decode(k.b, k.n, &d)) CHECK(!memcmp(k.b, old.b, SIZE) || !memcmp(k.b, now.b, SIZE));
			}
	printf("ok  corruption: %d single byte changes refused\n", n);
}

// one start after another on the same disk
struct Pc {
	Block disk{};
	Machine m{};
	uint32_t a = 0;
	// false: the chip is left alone. true: it was touched, and the proofs run now
	bool start(int build, bool retry = false)
	{
		a = boot(&m, READ_OK, disk.b, disk.n, BUILDS[build], retry);
		land();
		return m.phase == TOUCHING;
	}
	void land()
	{
		while (a & WRITE) {
			disk = blockOf(m.note);
			a = written(&m, true);
		}
	}
	// a start with anxgen9=3 whose proofs pass
	bool offer(int build)
	{
		if (!start(build)) return false;
		a = passed(&m, USE_DESKTOP);
		return mayOpen(&m);
	}
	void good()
	{
		asked(&m);
		picture(&m);
		a = tick(&m, STAY_MS);
		land();
	}
};

void builds()
{
	Pc pc;
	CHECK(pc.start(0));			// hangs in the proofs
	CHECK(!pc.start(0) && pc.m.why == FAILED_LAST);
	CHECK(pc.offer(0));			// one clean start later; the power goes while the desktop starts
	CHECK(!pc.start(0));
	for (int i = 0; i < 5; i++) CHECK(!pc.start(0, true) && pc.m.why == GIVEN_UP);
	CHECK(pc.start(1));			// a new build starts fresh
	CHECK(!pc.start(1));
	CHECK(pc.offer(1));			// one failure of its own only: not given up
	pc.good();
	CHECK(pc.m.phase == GOOD);
	CHECK(pc.start(1));			// and after a good one the count starts over
	CHECK(!pc.start(1));
	CHECK(pc.start(1));
	// an update right after a hang starts fresh, and so does a removed note
	Pc up;
	CHECK(up.start(0));
	CHECK(up.start(1));
	CHECK(!up.start(1));
	up.disk = Block{};
	CHECK(up.start(1));
	// proofs that fail with the PC going on: not repeated unasked, repeated when asked for by hand or by a new build
	Pc bad;
	CHECK(bad.start(0));
	bad.a = proofsFailed(&bad.m);
	bad.land();
	CHECK(!bad.start(0) && bad.m.why == PROOFS_FAILED && !bad.a);
	CHECK(bad.start(0, true));
	CHECK(!bad.start(0));			// that run hung: an ordinary failure now
	CHECK(bad.m.why == FAILED_LAST);
	bad.disk = note(REFUSED, 0, 0);
	CHECK(bad.start(1));
	// D9: a flag in the note stays while the build does
	Pc f;
	Note n;
	CHECK(decode(note(SETTLED, 0, 0).b, SIZE, &n));
	n.flags = 1;
	f.disk = blockOf(n);
	CHECK(f.offer(0));
	f.good();
	CHECK(decode(f.disk.b, SIZE, &n) && n.flags == 1);
	CHECK(f.start(1) && decode(f.disk.b, SIZE, &n) && !n.flags);
	printf("ok  two builds, failed proofs\n");
}

void limits()
{
	CHECK(useFor(3, true) == USE_DESKTOP && useFor(3, false) == USE_ROOT);
	CHECK(useFor(2, true) == USE_ROOT && useFor(1, true) == USE_NONE);
	Pc pc;
	CHECK(pc.offer(0));
	CHECK(!asked(&pc.m));
	CHECK(!tick(&pc.m, NO_PICTURE_MS - 1) && mayOpen(&pc.m));
	CHECK(tick(&pc.m, 1) == (TAKE | RESTART) && !mayOpen(&pc.m) && pc.m.why == NO_PICTURE);
	CHECK(!pc.start(0));

	Pc st;
	CHECK(st.offer(0));
	asked(&st.m);
	picture(&st.m);
	CHECK(!tick(&st.m, STAY_MS - 1));
	g9start::sleep(&st.m);
	CHECK(!tick(&st.m, 0xFFFFFFFF));
	wake(&st.m);
	CHECK(tick(&st.m, 1) == WRITE && st.m.phase == GOOD);
	// anxgen9=2: the core's staying settles it, and nobody but root has it
	Pc two;
	CHECK(two.start(0, true));
	CHECK(!passed(&two.m, USE_ROOT) && !mayOpen(&two.m));
	CHECK(!tick(&two.m, STAY_MS - 1));
	CHECK(tick(&two.m, 1) == WRITE && two.m.note.state == SETTLED);
	// a huge step must not wrap a counter
	Pc big;
	CHECK(big.offer(0));
	asked(&big.m);
	tick(&big.m, 1);
	CHECK(tick(&big.m, 0xFFFFFFFF) == (TAKE | RESTART));
	// logging out now and then is no crash loop
	Pc out;
	CHECK(out.offer(0));
	out.good();
	for (int i = 0; i < 20; i++) {
		asked(&out.m);
		picture(&out.m);
		CHECK(!died(&out.m));
		tick(&out.m, DEATH_WINDOW_MS / 2);
	}
	CHECK(mayOpen(&out.m));
	// the chip is lost long after a good start: the next start is warned
	Pc late;
	CHECK(late.offer(0));
	late.good();
	late.a = lost(&late.m);
	CHECK(late.a == (TAKE | RESTART | WRITE));
	late.land();
	CHECK(!late.start(0));
	// no Vulkan device: taken at once without a restart, and counted like any failure
	Pc vk;
	for (int i = 0; i < 2; i++) {
		CHECK(vk.offer(0));
		asked(&vk.m);
		vk.a = noVulkan(&vk.m);
		CHECK(vk.a == TAKE && !mayOpen(&vk.m));
		CHECK(!asked(&vk.m));
		CHECK(!vk.start(0));
	}
	CHECK(!vk.start(0) && vk.m.why == GIVEN_UP);
	CHECK(vk.offer(1));
	printf("ok  limits\n");
}

}

int main()
{
	corruption();
	builds();
	limits();
	search();
	printf("%d checks, %d failed\n", checks, failed);
	return failed != 0;
}
