// AnathemaURE.cpp itself on a made-up IOKit with an RTL8153 behind it (fake.h): traffic, unplugging at every single request,
// a port that loses its power while the computer sleeps, stalls, and who gets the adapter. Run by run.sh.
#define private public
#include "../AnathemaURE.cpp"
#undef private

std::string bootArgs = "anxure=1"; bool verbose;
static int composites; struct Composite : IOService { Composite() { composites++; } ~Composite() override { composites--; } IOService *probe(IOService *p, SInt32 *s) override { assert(provider == p && table && table->m.count("IOClass")); *s += 5; return this; } };
static bool haveComposite = true; OSObject *OSMetaClass::allocClassWithName(const char *n) { assert(!strcmp(n, "AppleUSBHostCompositeDevice")); return haveComposite ? new Composite : nullptr; }

IOReturn Chip::request(const StandardUSB::DeviceRequest &q, void *b, uint32_t &done) {
    assert(q.bRequest == 5 && (q.bmRequestType & 0x7f) == 0x40); done = 0;
    if ((int)requests++ == dieAt) { there = false; if (died) died(); }
    if (!there || quiet) return there ? kIOReturnTimeout : kIOReturnNotResponding;
    const bool usb = !(q.wIndex & 0x100), in = q.bmRequestType & 0x80; const uint8_t en = q.wIndex & 0xff; assert(!(q.wValue & 3) && (q.wLength == 4 || q.wLength == 8));
    for (int i = 0; i < q.wLength; i += 4) { const uint32_t reg = q.wValue + i; uint8_t *p = (uint8_t *)b + i; uint32_t v; memcpy(&v, p, 4);
        if (!usb && (reg & 0xf000) == 0xb000) { const uint16_t a = (at(0xe86c) & 0xf000) | (reg & 0xffc); if (in) v = ocp[a] | (uint32_t)ocp[a + 2] << 16; else { if (en & 1) ocp[a] = v; if (en & 4) ocp[a + 2] = v >> 16; } }
        else if (in) v = at(reg, usb);
        else { uint32_t m = 0; for (int k = 0; k < 4; k++) if (en & (1 << k) || q.wLength == 8) m |= 0xffu << 8 * k; uint32_t &x = at(reg, usb); x = (x & ~m) | (v & m); if (!usb && reg == 0xe810) { if (x & 0x10000000) x &= ~0x1c000000; } if (!usb && reg == 0xe84c) x |= 2u << 24; }   // its reset ends at once, its list is always ready
        if (in) memcpy(p, &v, 4); }
    done = q.wLength; return 0;
}

// The adapter in its port with its driver, and the kernel around the two.
struct Rig { Chip chip; IOUSBHostInterface *port = new IOUSBHostInterface; AnathemaURE *d = nullptr; bool started = false;
    Rig() { port->chip = &chip; }
    bool start() { d = new AnathemaURE; d->init(nullptr); SInt32 score = 0; assert(d->attach(port)); assert(d->probe(port, &score) == d); started = d->start(port); return started; }
    bool up() { const bool ok = d->enable(d->netif) == kIOReturnSuccess; d->up = ok; return ok; }
    void loop(int n = 20) { while (n-- && d) { if (d->refill && d->refill->added && d->refill->pending) { d->refill->pending = false; d->serviceRx(d, d->refill, 1); continue; } auto *q = d->fq; if (q && q->running && q->kicked) { q->kicked = false; while (!q->q.empty()) { mbuf_t m = q->q.front(); if (d->outputPacket(m, nullptr) == (UInt32)kIOReturnOutputStall) break; q->q.pop_front(); } continue; } break; } }
    unsigned second() { auto *t = d->timer; if (!t || !t->added || !t->due) return 0; const unsigned ms = t->due; t->due = 0; t->act(d, t); loop(); return ms; }     // to the timer's next end
    void send(int n = 1) { while (n--) { auto *m = new Mbuf; m->d.assign(100, 7); if (d->fq->running) d->fq->q.push_back(m); else delete m; } d->fq->kicked = true; loop(); }
    bool receive(int frames = 1) { if (!port->in || port->in->q.empty() || port->in->halted || !chip.running()) return false; uint8_t *b = port->in->q.front().md->p; uint32_t at = 0; for (int i = 0; i < frames; i++) { memset(b + at, 0, 24); OSWriteLittleInt32(b, at, 104); memset(b + at + 24, 9, 104); at += 24 + 104; } port->in->finish(0, at); loop(); return true; }
    bool works() { const auto in = d->stats->inputPackets, out = d->stats->outputPackets; if (!receive(3)) return false; send(); while (!port->out->q.empty()) port->out->finish(0, 0); loop(); return d->stats->inputPackets == in + 3 && d->stats->outputPackets == out + 1 && port->in->q.size() == kNumRx; }
    void sleep(bool powerLost) { d->setPowerState(0, d); if (powerLost) chip.power(); } void wake() { d->setPowerState(1, d); loop(); }
    // What the USB family does when the device is gone: the transfers fail, in any order with the driver's own work, then the interface ends.
    void unplug() { chip.there = false; if (port->in) port->in->all(kIOReturnNotResponding); if (port->out) port->out->all(kIOReturnNotResponding); loop(3); }
    void end() { if (!d) return; if (port->in) port->in->dead = true; if (port->out) port->out->dead = true; d->inactive = true; if (started) { d->willTerminate(port, 0); const unsigned asked = chip.requests, ios = (port->in ? port->in->ios : 0) + (port->out ? port->out->ios : 0); loop(); second(); d->stop(port); assert(chip.requests == asked && ios == port->in->ios + port->out->ios); } d->detach(port); assert(!port->user); d->release(); d = nullptr; }
    ~Rig() { end(); port->release(); } };
static void clean(const char *what, int at = -1) { if (OSObject::live || Mbuf::live) { printf("FAIL %s %d: %d objects and %d packets left\n", what, at, OSObject::live, Mbuf::live); exit(1); } }
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int main(int c, char **) { verbose = c > 1; setvbuf(stdout, nullptr, _IOLBF, 0);
    // Who gets the adapter. Only anxure=1 takes it from Apple's drivers.
    for (const char *a : {"", "anxure=0", "anxure=2", "keepsyms=1", "anxure=1"}) { bootArgs = a; const bool want = !strcmp(a, "anxure=1");
        for (bool have : {true, false}) { haveComposite = have; auto *dev = new IOService; auto *t = new OSDictionary; auto *s = new AnathemaURESelect; s->init(t); t->release(); SInt32 score = 11000; IOService *r = s->probe(dev, &score); CHECK(!!r == (want && have)); CHECK(!r || (r != s && score == 11005 && !r->provider)); if (r) r->retain(); s->release(); CHECK(composites == !!r); if (r) r->release(); dev->release(); clean("choice"); }
        auto *d = new AnathemaURE; d->init(nullptr); SInt32 n = 0; CHECK(!!d->probe(nullptr, &n) == want); d->release(); clean("probe"); }
    haveComposite = true; puts("ok   the adapter is taken with anxure=1 alone");

    { Rig g; CHECK(g.start() && g.d->macAddr.bytes[5] == 0x87); CHECK(g.up()); g.second(); CHECK(g.d->linkUp && g.d->linkSpeed == 1000); for (int i = 0; i < 50; i++) CHECK(g.works());
      for (int i = 0; i < 40; i++) g.send(); CHECK(g.port->out->q.size() == kNumTx && g.d->fq->q.size() == 8); while (!g.port->out->q.empty()) { g.port->out->finish(0, 0); g.loop(); } CHECK(g.d->fq->q.empty() && g.works());
      CHECK(!g.d->disable(g.d->netif) && !g.chip.running() && g.port->in->q.empty()); CHECK(g.up()); g.second(); CHECK(g.works()); } clean("traffic"); puts("ok   traffic, a full queue, down and up");

    // Unplugged in traffic, with transfers under way and packets waiting, the failures told before the driver's end or not at all before it.
    for (int told = 0; told < 2; told++) { Rig g; CHECK(g.start() && g.up()); g.second(); g.send(40); if (told) g.unplug(); else g.chip.there = false; const uint64_t slept = msSlept; if (!told) g.second(); g.end(); CHECK(msSlept == slept); } clean("unplugged"); puts("ok   unplugged in traffic");
    // A pipe that refuses the abort: its transfers come back later, and then find the driver.
    { auto *g = new Rig; CHECK(g->start() && g->up()); g->second(); g->send(5); g->chip.there = false; IOUSBHostPipe *in = g->port->in, *out = g->port->out; in->retain(); out->retain(); in->refuses = out->refuses = true; int polls = 0; whileAsleep = [&] { if (++polls == 3) { in->all(kIOReturnNotResponding); out->all(kIOReturnNotResponding); } }; g->end(); whileAsleep = nullptr; CHECK(polls == 3); in->release(); out->release(); delete g; clean("late"); }
    { auto *g = new Rig; CHECK(g->start() && g->up()); g->second(); g->send(5); g->chip.there = false; IOUSBHostPipe *in = g->port->in, *out = g->port->out; in->retain(); out->retain(); in->refuses = out->refuses = true; g->end(); CHECK(in->q.size() == kNumRx && out->q.size() == 5); delete g; CHECK(OSObject::live > 2); in->all(kIOReturnNotResponding); out->all(kIOReturnNotResponding); in->release(); out->release(); clean("later than that"); } puts("ok   transfers that come back late");

    // Gone at each request of its whole life: starting, coming up, traffic, sleep, waking, and stopping.
    auto life = [](Rig &g) { if (!g.start()) return; g.d->setMulticastMode(true); if (g.up()) { g.second(); g.works(); g.second(); } g.sleep(true); g.wake(); g.second(); g.works(); g.d->disable(g.d->netif); g.d->up = false; g.up(); g.second(); g.works(); };
    unsigned total; { Rig g; life(g); CHECK(g.works()); total = g.chip.requests; } clean("a life");
    for (int transfers = 0; transfers < 2; transfers++) for (unsigned at = 0; at < total; at++) { { Rig g; g.chip.dieAt = at; if (transfers) g.chip.died = [&g] { if (g.port->in) g.port->in->all(kIOReturnNotResponding); if (g.port->out) g.port->out->all(kIOReturnNotResponding); }; life(g); } clean("gone at request", at); } printf("ok   gone at each of %u requests\n", total);

    // Sleep in traffic. The port loses its power or keeps it, and the adapter answers again at once, late, or never.
    for (int lost = 0; lost < 2; lost++) for (int late : {0, 1, 3, 7}) { Rig g; CHECK(g.start() && g.up()); g.second(); g.send(40); g.sleep(lost); CHECK(g.port->in->q.empty() && g.port->out->q.empty() && g.d->fq->q.empty() && !g.d->timer->due); CHECK(g.d->enable(g.d->netif) == kIOReturnOffline); g.chip.quiet = late; g.wake(); CHECK(g.d->enabled == !late); unsigned waited = 0; for (int i = 1; i <= late; i++) { g.chip.quiet = i != late; waited += g.second() / 1000; } CHECK(waited == (late ? (late == 7 ? 91u : (1u << late) - 1) : 0u)); g.second(); CHECK(g.d->linkUp && g.works() && g.d->power.restores == 1 && g.d->num["URE resumes"] == 1); } clean("sleep");
    { Rig g; CHECK(g.start() && g.up()); g.second(); g.sleep(true); g.chip.quiet = true; g.wake(); unsigned s = 0, n = 0; while (unsigned ms = g.second()) { s += ms / 1000; CHECK(++n < 20); } CHECK(n == 8 && s == 121); g.chip.quiet = false; CHECK(!g.d->enabled); g.d->disable(g.d->netif); CHECK(g.up()); g.second(); CHECK(g.works()); g.sleep(true); g.chip.quiet = true; g.wake(); CHECK(g.d->timer->due == 1000); g.sleep(true); CHECK(!g.d->timer->due); g.chip.quiet = false; g.wake(); g.second(); CHECK(g.works()); } clean("never back"); puts("ok   sleep with and without the port's power, an adapter that is late, or never back");
    { Rig g; CHECK(g.start() && g.up()); g.second(); g.sleep(true); g.d->disable(g.d->netif); g.d->up = false; g.wake(); CHECK(!g.d->enabled && !g.d->timer->due); CHECK(g.up()); g.second(); CHECK(g.works()); g.sleep(true); g.chip.quiet = true; g.wake(); CHECK(g.d->timer->due); g.d->disable(g.d->netif); g.d->up = false; CHECK(!g.d->timer->due && !g.second() && !g.d->enabled); } clean("down asleep");
    for (int lost = 0; lost < 2; lost++) { Rig g; CHECK(g.start() && g.up()); g.second(); g.send(5); g.sleep(lost); g.unplug(); if (!lost) g.wake(); } clean("unplugged asleep"); puts("ok   the interface taken down, or the adapter unplugged, while asleep");

    // Stalls: one is cleared at once, a pipe that keeps failing once a second, and both directions go on.
    { Rig g; CHECK(g.start() && g.up()); g.second(); CHECK(g.port->in->clears == 0); for (int i = 0; i < 5; i++) { g.port->in->finish(kUSBHostReturnPipeStalled, 0); g.loop(); CHECK(g.works()); g.second(); g.send(); g.port->out->finish(kUSBHostReturnPipeStalled, 0); g.loop(); CHECK(g.works()); g.second(); } CHECK(g.port->in->clears == 5 && g.port->out->clears == 5);
      const unsigned before = g.port->in->clears; for (int s = 0; s < 10; s++) { for (int i = 0; i < 50 && !g.port->in->q.empty(); i++) { g.port->in->finish(kIOReturnIOError, 0); g.loop(); } g.second(); } CHECK(g.port->in->clears - before <= 20); g.second(); CHECK(g.works());
      g.send(); g.port->out->finish(kIOReturnTimeout, 0); g.loop(); CHECK(g.port->out->clears == 5 && g.works()); } clean("stall"); puts("ok   stalled pipes");

    // The chip stops answering with the interface up, and is started anew when it does again. A single lost answer changes nothing.
    { Rig g; CHECK(g.start() && g.up()); g.second(); g.chip.quiet = true; g.second(); g.chip.quiet = false; CHECK(g.d->linkUp && g.works()); g.second(); CHECK(!g.d->power.losses); g.chip.quiet = true; g.second(); g.second(); g.second(); CHECK(!g.d->enabled && g.d->power.losses == 1 && g.d->timer->due); g.chip.power(); g.chip.quiet = false; g.second(); g.second(); CHECK(g.d->linkUp && g.works() && g.d->num["URE losses"] == 1); } clean("silent"); puts("ok   a chip that stops answering");

    bool tried = false; { Rig g; g.chip.at(0xe610) = 0x6000u << 16; CHECK(!g.start()); tried = true; } CHECK(tried); clean("another chip"); puts("ok   another revision is refused"); puts("ure lifecycle: ok"); }
