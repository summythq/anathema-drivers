// host test for hwp.h: clang++ -std=gnu++17 -o /tmp/t test.cpp && /tmp/t
#include "hwp.h"
#include <assert.h>
#include <map>
#include <stdio.h>
// a processor whose HWP registers fault until HWP is on, and which panics (assert) on a write that would fault
struct Fake {
    std::map<uint32_t, uint64_t> reg; int writes = 0;
    bool on() { return reg[kMsrPmEnable] & 1; }
    bool exists(uint32_t m) { return reg.count(m) && (on() || (m != kMsrHwpCap && m != kMsrHwpRequest)); }
    bool read(uint32_t m, uint64_t *v) { if (!exists(m)) return false; *v = reg[m]; return true; }
    void write(uint32_t m, uint64_t v) { assert(exists(m)); reg[m] = v; writes++; }
};
static Fake cpu(uint32_t cap) { Fake f; f.reg = {{kMsrPmEnable, 0}, {kMsrHwpCap, cap}, {kMsrHwpRequest, 0x8000ff01}, {kMsrHwpInterrupt, 1}, {kMsrPerfCtl, 0x900}}; return f; }
int main() {
    assert(hwpRequest(0x010c1a4d, true) == 0x80004d01);
    assert(hwpRequest(0x010c1a4d, false) == 0x00004d01);
    assert(!hwpRequest(0, true) && !hwpRequest(0x00101a4d, true) && !hwpRequest(0x010c4d1a, true) && !hwpRequest(0x100c1a4d, true) && !hwpRequest(0x01601a4d, true));
    for (uint64_t cap = 0; cap < 0x100000000ull; cap += 0x00031357) {      // whole range, never beyond the stated limits, nothing in "desired"
        uint32_t r = hwpRequest((uint32_t)cap, true);
        assert(!r || ((r >> 8 & 0xff) == (cap & 0xff) && (r & 0xff) == cap >> 24 && (r & 0xff) <= (r >> 8 & 0xff) && !(r >> 16 & 0xff)));
    }
    { Fake f = cpu(0x010c1a4d); HwpRow r = {}; hwpLook(f, r); assert(!f.writes && !(r.enableBefore & 1) && !r.cap && r.ctl == 0x900);    // looking changes nothing
      hwpApply(f, true, true, r); assert(r.ok && f.on() && f.reg[kMsrHwpRequest] == 0x80004d01 && f.reg[kMsrHwpInterrupt] == 0);
      hwpApply(f, true, true, r); assert(r.ok); }                                                                     // again after sleep
    { Fake f = cpu(0); HwpRow r = {}; hwpApply(f, true, true, r); assert(!r.ok && f.reg[kMsrHwpRequest] == 0x8000ff01); }     // senseless capability: request untouched
    { Fake f; HwpRow r = {}; hwpLook(f, r); hwpApply(f, true, true, r); assert(!r.ok && !f.writes); }                 // no such registers: no write
    { Fake f = cpu(0x010c1a4d); f.reg.erase(kMsrHwpInterrupt); HwpRow r = {}; hwpApply(f, false, true, r); assert(r.ok); }
    { Fake f = cpu(0x010c1a4d); HwpRow rows[3] = {};
      rows[0].seen = rows[2].seen = true;
      for (auto &r : rows) hwpApply(f, true, true, r);
      assert(hwpReadbacks(rows) == 2);     // count only CPUs seen at boot
      hwpBeginResume(rows);
      assert(hwpReadbacks(rows) == 0);
      hwpApply(f, true, true, rows[2]);
      assert(hwpReadbacks(rows) == 1);     // CPU 0 did not participate
      hwpBeginResume(rows);
      f.reg.erase(kMsrHwpRequest);
      hwpApply(f, true, true, rows[2]);
      assert(hwpReadbacks(rows) == 0); }   // no stale success after a fault
    puts("hwp: ok");
}
