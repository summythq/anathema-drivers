/*
 * A key message from the access point in the middle of a scan (host test, the driver's own source on kit.h). The access point repeats
 * it for some three seconds and then lets the client go; a scan of all channels takes longer. So the scan ends early, and the message
 * is still there for the control loop.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "../../src/iwl/IwlBackend.cpp"
#include "fake_card.h"

static int bad;
static IwlBackend *b;
static uint64_t scanEnds, keyAt;
static bool busy, aborted;

static void tick()
{
	if (busy)
		return;
	busy = true;
	if (keyAt && nowMs() >= keyAt) { keyAt = 0; b->events |= EV_EAPOL; }
	if (scanEnds && nowMs() >= scanEnds) { scanEnds = 0; b->events |= EV_SCAN_DONE; }
	if (b->cmdWaiting && !b->fwDead) {
		const uint8_t *c = b->cmdBuf.va + (size_t)((b->cmdWrite - 1) & (b->cmdQueueSize - 1)) * kCmdBufSize;
		uint8_t a[16] = { c[0], c[1], c[2], c[3] };
		if (WIDE_ID(c[1], c[0]) == WIDE_ID(LONG_GROUP, SCAN_ABORT_UMAC)) { aborted = true; scanEnds = nowMs(); }
		b->wl->closeGate(); b->handlePacket(a, 8); b->wl->openGate();
	}
	busy = false;
}

/* Use the real request and RX paths. Preempt the control thread at the first
 * unlock after it publishes a scan, before sendCmd can take the command lock. */
enum Trial { Complete, Aborted, Invalid, Noise, Preempt, Refused, Raced, During, Caller, Key, NoEnd, Next };
static Trial trial;
static unsigned requests, stops;
static bool interrupted, wrongOrder;

static void interruptScan(IOLock *l)
{
	if (l != b->evLock || !b->scanning)
		return;
	kitOnUnlock = nullptr;
	interrupted = true;
	b->abortScan();
	b->abortScan();
}

static void endScan(uint8_t status, int delta = 0, int cut = 0)
{
	uint8_t p[20] = {0x0f, 0, 0, 0x80};
	uint32_t uid = b->scanUid + delta;
	memcpy(p + 4, &uid, 4);
	p[10] = status;
	b->wl->closeGate(); b->handlePacket(p, sizeof p - cut); b->wl->openGate();
}

static void answer()
{
	if (!b->cmdWaiting) {
		if (trial == Next && requests && !interrupted) {
			interrupted = true;
			endScan(1);             /* let a leaked stop wake the next waiter first */
		}
		if (trial == Caller && !interrupted)
			interruptScan(b->evLock);
		return;
	}
	auto slots = b->dev->gen == IWL_GEN1 ? (unsigned)kCmdQueueSize : (unsigned)b->cmdQueueSize;
	const uint8_t *c = b->cmdBuf.va + (size_t)((b->cmdWrite - 1) & (slots - 1)) * kCmdBufSize;
	uint8_t a[8] = {c[0], c[1], c[2], c[3]};
	bool stop = c[0] == 0x0e;
	/* The v8 request starts with flags. Abort and the newer request start with UID. */
	unsigned offset = !stop && b->dev->gen == IWL_GEN1 ? 12 : 8;
	KIT_CHECK((stop || c[0] == 0x0d) && c[1] == 1 && le32(c + offset) == b->scanUid, "command or UID");
	if (stop) {
		wrongOrder |= requests != 1;
		stops++;
		if (trial != NoEnd) endScan(2);
	} else {
		requests++;
		if (trial == Refused) a[4] = 1;
		if (trial == During) interruptScan(b->evLock);
		if (trial == Key) b->post(EV_EAPOL);
		if (trial == Noise || trial == Next) { endScan(2, -1); endScan(0, 0, 1); }
		if (trial == Aborted || trial == Invalid) { endScan(trial == Aborted ? 2 : 0); endScan(1); }
		if (trial == Complete || trial == Noise || trial == Raced) { endScan(1); endScan(2); }
	}
	b->wl->closeGate(); b->handlePacket(a, sizeof a); b->wl->openGate();
}

static void outcomes(const FakeCard &card)
{
	FakeClient cl;
	auto pci = fakePci(card);
	b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, pci, &cl);
	KIT_CHECK(b, "no backend");
	b->up = true;
	b->transInit();
	b->ctlThread = current_thread();
	if (b->dev->gen == IWL_GEN1) {
		auto *g = (IwlGen1Backend *)b;
		g->nChan = 1; g->chan[0] = 6;
	}
	WiFiScanRequest q = {};
	q.nChannels = 1; q.channels[0] = 6;
	const Trial cases[] = {Complete, Aborted, Invalid, Noise, Preempt, Refused, Next, Raced, Next, Caller, Key, NoEnd, Next, During, Next};
	for (Trial t : cases) {
		trial = t;
		requests = stops = 0;
		wrongOrder = interrupted = false;
		b->keysSet = t == Key;
		b->linkState = b->keysSet ? kLinkUp : kLinkDown;
		bool early = t == Preempt || t == Refused || t == Raced || t == NoEnd;
		kitOnUnlock = early ? interruptScan : nullptr;
		kitOnSleep = answer;
		uint32_t uid = b->scanUid;
		uint64_t start = nowMs();
		int r = b->doScan(q);
		uint64_t elapsed = nowMs() - start;
		kitOnSleep = nullptr; kitOnUnlock = nullptr;
		int want = t == NoEnd ? kWiFiErrTimeout : t == Aborted || t == Invalid || t == Refused ? kWiFiErrIO : kWiFiOK;
		bool cancel = t == Preempt || t == During || t == Caller || t == Key || t == NoEnd;
		if (r != want || wrongOrder || (t == NoEnd ? elapsed < 10000 || elapsed > 10020 : elapsed > 20) ||
		    requests != 1 || stops != cancel || ((early || t == Next || t == Caller || t == During) && !interrupted) ||
		    b->scanning || b->fwDead || b->scanUid != uid + 1 || !!(b->events & EV_EAPOL) != (t == Key)) {
			printf("FAIL %s case %d rc %d requests %u stops %u out of order %d\n", card.name, t, r, requests, stops, wrongOrder);
			bad++;
		}
		b->events &= ~EV_EAPOL;
		endScan(1);
		if (b->events & EV_SCAN_DONE) {
			printf("FAIL %s late completion\n", card.name);
			bad++;
		}
	}
	b->ctlThread = nullptr;
	delete b; pci->release();
}

int main()
{
	kitQuiet = true;
	for (const FakeCard &card : kCards) outcomes(card);
	for (const FakeCard &card : kCards)
		for (int up = 0; up < 2; up++) {
			FakeClient cl;
			IOPCIDevice *pci = fakePci(card);
			b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
			KIT_CHECK(b, "no backend: %s", kitLastLog);
			memcpy(b->mac, "\x02\x11\x22\x33\x44\x55", 6);
			b->up = true;
			b->transInit();
			b->linkState = up ? kLinkUp : kLinkDown;
			b->keysSet = up;
			b->scanning = true;
			aborted = false;
			uint64_t t = nowMs();
			scanEnds = t + 4000; keyAt = t + 300;
			kitOnSleep = tick;
			int r = b->finishScan(t);
			t = nowMs() - t;
			kitOnSleep = nullptr;
			/* without a link such a message means nothing here, and the scan goes on */
			if (r || aborted != (up != 0) || (up ? t > 400 : t < 4000)) {
				bad++; printf("FAIL %s, link %s: the scan ended after %llu ms (%d)\n", card.name, up ? "up" : "down", (unsigned long long)t, r);
			}
			if (!(b->events & EV_EAPOL)) { bad++; printf("FAIL %s: the key message is forgotten\n", card.name); }
			delete b;
		}
	printf(bad ? "%d FAILED\n" : "test_scan_key: ok\n", bad);
	return bad != 0;
}
