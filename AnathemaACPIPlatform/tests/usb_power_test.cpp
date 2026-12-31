#include "../usb_power.h"
#include <cassert>
#include <cstdio>

int main() {
    unsigned reads = 0, id = 0x7e7d8086, next = 0x80, pointer = 0x40, head = 1;
    auto read = [&](unsigned bus, unsigned dev, unsigned fn, unsigned reg, unsigned bits) -> unsigned {
        assert(!bus && !fn && (dev == 0x14 || dev == 0x0d) && ++reads < 100);
        switch (reg) {
        case 0: assert(bits == 32); return id;
        case 8: return 0x0c033001;
        case 0x0e: return 0x80;
        case 6: return 0x10;
        case 0x34: assert(bits == 8); return pointer;
        case 0x40: return (next << 8) | 5;
        case 0x80: case 0xfc: assert(bits == 16); return head;
        default: assert(false); return 0;
        }
    };
    assert(!UsbPower::pmcsr(5, read) && !reads);
    assert(UsbPower::pmcsr(0x14, read) == 0x84);
    assert(!UsbPower::pmcsr(0x0d, read));
    id = 0x7ec08086;
    assert(UsbPower::pmcsr(0x0d, read) == 0x84);
    next = 0x40;
    assert(!UsbPower::pmcsr(0x0d, read)); // cyclic list
    pointer = 0xfc;
    assert(!UsbPower::pmcsr(0x0d, read)); // PMCSR outside conventional space
    pointer = 0x41;
    assert(!UsbPower::pmcsr(0x0d, read));
    pointer = 0x80;
    head = 0xffff;
    assert(!UsbPower::pmcsr(0x0d, read));

    UsbPower::Trace t{};
    t.record(0, false, 3);
    t.offset = 0x84;
    t.record(0x184, false, 3);
    assert(!t.snapshot());
    t.record(0x84, false, 0);
    t.record(0x84, true, 3);
    assert(t.snapshot() == 0x200000018ULL); // request alone
    t.record(0x84, false, 0xffff);
    assert(t.snapshot() == 0x300000189ULL); // inaccessible is not D3
    t.record(0x84, false, 3);
    t.record(0x84, false, 0x103);
    t.record(0x84, true, 0);
    t.record(0x84, false, 0);
    assert(t.snapshot() == 0x600189451ULL);
    for (unsigned i = 0; i < 12; ++i) t.record(0x84, false, i & 3);
    assert(t.snapshot() == 0x1112341234ULL);
    puts("p1 usb pmcsr observation: ok");
}
