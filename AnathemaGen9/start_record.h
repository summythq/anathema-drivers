// start_record: the safe start (SPEC D6, D7), as a state machine with no operating system in it. It decides at a start whether the
// chip may be touched at all, what goes into the note on the disk, when the window server is offered the chip and when it is taken
// away from it. The caller (kext/start_wire.cpp) reads and writes the note (kext/start_store.cpp), feeds the events in from one
// thread and does what the returned actions say.
//
// The one rule everything rests on: nothing is written to the chip before a note "trying" is durably on the disk, and that note is
// replaced only by proofs that failed with the PC still going, by a use of the chip that stayed, or by a clean shutdown that says
// nothing against it. So whatever ends a start (power cut, hang, panic) leaves "trying" behind, and the next start leaves the chip
// alone.
//
// Trying again: after one failed start the chip is left alone for one clean start and then tried again, because one power cut may
// well have been nobody's fault; after two in a row it stays alone for that build, because a hang that repeats will keep repeating.
// Another build, or no note (the file removed), starts fresh.
//
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace g9start {

constexpr uint32_t MAGIC = 0x39477441;		// "AtG9"
constexpr uint32_t VERSION = 1;
constexpr size_t BUILD = 16;

// REFUSED: the proofs failed and the PC went on; the same build need not run them again unasked
enum State : uint32_t { SETTLED = 1, TRYING = 2, REFUSED = 3 };

// The note as it lies on the disk (little endian, no padding). One write of 48 bytes: a torn one fails the checksum
struct Note {
	uint32_t magic, version;
	char build[BUILD];		// of the kext that wrote it, zero filled
	uint64_t boots;			// starts that wrote a note, for whoever reads the file
	uint32_t state;			// State
	uint32_t failures;		// failed starts in a row, of this build
	uint32_t flags;			// none yet: kept as found while the build is the same (SPEC D9 needs one that stays)
	uint32_t crc;			// CRC-32 of all before it
};
static_assert(sizeof(Note) == 48, "the note's format");

// after this many failed starts in a row the same build leaves the chip alone for good
constexpr uint32_t GIVE_UP = 2;
// all times are time awake
constexpr uint32_t NO_PICTURE_MS = 180000;	// asked for the chip, nothing drawn: take it away
constexpr uint32_t STAY_MS = 120000;		// a picture this old is believed: long enough for a user to give up on a black screen
constexpr uint32_t DEATH_WINDOW_MS = 600000;
constexpr uint32_t DEATHS = 3;			// window server deaths within the window: it is crashing, not logging out

enum Read { READ_OK, READ_FAILED };		// READ_OK with length 0: there is no note yet

enum Why : uint32_t {
	ALLOWED, UNREADABLE, DOUBT, FAILED_LAST, GIVEN_UP, PROOFS_FAILED, UNWRITABLE, NO_PICTURE, CHIP_LOST, CRASHING, SHUTDOWN, WAITING,
	NO_USE, NO_VULKAN,
};
enum Phase : uint32_t {
	OFF,		// the chip is not to be touched, or no more than it has been
	ARMING,		// "trying" is being written
	TOUCHING,	// it is on the disk: proofs and g9Start run
	OFFERED,	// the core runs, for the window server or for root; the note still says "trying"
	GOOD,		// as OFFERED, and that stayed
};
enum Action : uint32_t {
	WRITE = 1,	// write m->note (encode), and report with written() while ARMING
	OFFER = 2,	// let the window server see the chip
	TAKE = 4,	// take it away
	RESTART = 8,	// and restart the window server, which may hold display pipes of the accelerated path
	TOUCH = 16,	// go on: run the proofs, then report with proofsFailed() or passed()
};
// what the chip is used for once the proofs passed: nothing more (anxgen9=1, or no service), root's programs, the desktop too
enum Use : uint32_t { USE_NONE, USE_ROOT, USE_DESKTOP };

struct Machine {
	Note note;				// what the disk should say
	Phase phase;
	Why why;
	uint32_t asked;				// a window server that asked is alive
	uint32_t everAsked;
	uint32_t picture;			// it has drawn
	uint32_t hadPicture;			// some window server of this start has
	uint32_t desktop;			// the use is USE_DESKTOP
	uint32_t offered;			// the chip was offered at some time of this start
	uint32_t lateRestart;			// one that opened too late has been restarted
	uint32_t asleep;
	uint32_t waitMs, stayMs, deaths, deathMs;
};

// What a core that runs is for, by anxgen9 (1, 2, 3). ownScreen: our framebuffer drives this chip's screen and anametal isn't 0;
// without that the desktop is not offered the chip (SPEC D15)
inline Use useFor(uint32_t mode, bool ownScreen) { return mode < 2 ? USE_NONE : mode == 3 && ownScreen ? USE_DESKTOP : USE_ROOT; }

void encode(const Note &n, uint8_t out[sizeof(Note)]);		// fills in the checksum
bool decode(const void *p, size_t n, Note *out);
const char *whyText(Why w);

// Once, at a start, before the chip is touched, with what the disk has. build: a string; its first BUILD characters count.
// retryProofs: somebody asked for the chip by hand (anxgen9 1 or 2), so proofs that failed before are run again
uint32_t boot(Machine *m, Read r, const void *bytes, size_t n, const char *build, bool retryProofs);
uint32_t written(Machine *m, bool ok);		// the note that boot() asked for is on the disk, or is not
uint32_t proofsFailed(Machine *m);		// or g9Start did; the PC goes on and the chip is not used
uint32_t passed(Machine *m, Use use);		// proofs passed and, unless USE_NONE, the core runs
uint32_t asked(Machine *m);			// a window server opened the chip
uint32_t picture(Machine *m);			// work of its was finished by the chip
uint32_t died(Machine *m);			// it is gone
uint32_t lost(Machine *m);			// the chip is lost
// The Metal layer found no usable Vulkan device. A failure of this start like the others, and counted: the next would find the
// same, and another build or a removed note starts fresh
uint32_t noVulkan(Machine *m);
uint32_t tick(Machine *m, uint32_t ms);		// ms have passed
uint32_t shutdown(Machine *m);			// the PC shuts down or restarts properly
void sleep(Machine *m);
void wake(Machine *m);
inline bool running(const Machine *m) { return m->phase == OFFERED || m->phase == GOOD; }
inline bool mayOpen(const Machine *m) { return m->desktop && running(m); }	// the window server

}
