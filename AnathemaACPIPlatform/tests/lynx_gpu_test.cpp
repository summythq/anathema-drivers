// c++ -std=c++17 -Wall -Wextra -Werror tests/lynx_gpu_test.cpp -o /tmp/lynx_gpu_test
#include "../lynx_gpu.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

struct Probe {
    unsigned state = LynxGPU::Check;
    unsigned reads = 0, reports = 0;
    bool excluded = false;
    // vendor/device, command, class/revision, header type, subsystem
    uint32_t intel[5] = {0x7d558086, 7, 0x03000008, 0, 0x223417aa};
    uint32_t nvidia[5] = {0x28b910de, 0, 0x030200a1, 0, 0x223417aa};

    uint32_t get(unsigned bus=1, unsigned dev=0, unsigned fn=0,
                 unsigned reg=0, unsigned width=32) {
        auto read = [&](unsigned b, unsigned d, unsigned f, unsigned r, unsigned w) -> uint32_t {
            ++reads;
            if (f || !((b == 0 && d == 2) || (b == 1 && d == 0))) return 0x77;
            const auto *p = b ? nvidia : intel;
            if (r == 0 && w == 32) return p[0];
            if (r == 4 && w == 16) return p[1];
            if (r == 8 && w == 32) return p[2];
            if (r == 0xe && w == 8) return p[3];
            if (r == 0x2c && w == 32) return p[4];
            if (r == 0xabc && w == 8) return 0x5a;
            assert(false);
            return 0;
        };
        auto report = [&](bool match) { ++reports; excluded = match; };
        return LynxGPU::configRead(state, bus, dev, fn, reg, width, read, report);
    }
};

int main() {
    Probe off;
    off.state = LynxGPU::Normal;
    assert(off.get() == off.nvidia[0] && off.get(1,0,0,0xabc,8) == 0x5a);
    assert(off.reads == 2 && off.reports == 0);
    Probe p;
    assert(p.get(0,2) == p.intel[0]);
    assert(p.get(2) == 0x77 && p.get(1,1) == 0x77 && p.get(1,0,1) == 0x77);
    assert(p.reads == 4 && p.reports == 0 && p.state == LynxGPU::Check);
    for (auto id : {0xffffffffu, 0u, 0xffff0001u}) {
        p.nvidia[0] = id;
        const auto before = p.reads;
        assert(p.get() == id && p.reads == before + 1);
        assert(p.reports == 0 && p.state == LynxGPU::Check);
    }
    p.nvidia[0] = 0x28b910de;
    assert(p.get(1,0,0,0,16) == 0xffff && p.excluded);
    const auto reads = p.reads;
    assert(p.get() == 0xffffffff && p.get(1,0,0,0xabc,8) == 0xff);
    assert(p.reports == 1 && p.reads == reads && p.get(1,0,1) == 0x77);
    auto keep = [](Probe x) {
        assert(x.get() == x.nvidia[0] && !x.excluded && x.state == LynxGPU::Normal);
        const auto n = x.reads;
        assert(x.get(1,0,0,0xabc,8) == 0x5a && x.reads == n+1 && x.reports == 1);
    };
    for (unsigned index : {0u, 2u, 4u}) {
        for (auto bit : {1u << 16, 1u << (index == 2 ? 8 : 0)}) {
            Probe a, b;
            a.intel[index] ^= bit;
            b.nvidia[index] ^= bit;
            keep(a);
            keep(b);
        }
    }
    for (auto cmd : {1u, 2u, 4u, 0xffffu}) {
        Probe a, b;
        a.intel[1] = cmd;
        b.nvidia[1] = cmd;
        keep(a);
        keep(b);
    }
    for (auto type : {1u, 0x80u}) {
        Probe x;
        x.nvidia[3] = type;
        keep(x);
    }
    puts("Lynx PCI filter tests passed");
}
