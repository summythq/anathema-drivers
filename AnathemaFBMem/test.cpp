#include "range.h"
#include <assert.h>
#include <stdio.h>

int main() {
    const auto size = [](uint64_t base, uint64_t pitch = 15360, uint64_t length = 0,
                         uint32_t vendor = 0x8086, uint32_t device = 0x7d55) {
        return p1ConsoleLength(vendor, device, base, 3840, 2400, pitch, 32, 0, length);
    };
    assert(size(0x80800000) == 36864000);
    assert(size(0x80800001, 15360, 67108864) == 36864000);
    assert(!size(0x80800000, 15360, 36863999));
    assert(!size(0x80800000, 15360, 0, 0x10de));
    assert(!size(0x80800000, 15360, 0, 0x8086, 0x1234));
    assert(!size(0xffffff8080800000ULL) && !size(0) && !size(0x80800000, UINT64_MAX));
    assert(!p1ConsoleLength(0x8086, 0x7d55, 0x80800000, 3840, 2400, 15360, 32, 1, 0));
    puts("P1 console range: ok");
}
