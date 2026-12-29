// SPDX-License-Identifier: MIT
#include "navi31.h"
#include <assert.h>
#include <string.h>

int main()
{
	assert(n31Target(0x1002, 0x744c));
	assert(!n31Target(0x1002, 0x13c0));
	assert(!n31Target(0x10de, 0x2f04));
	assert(!n31Target(0x10de, 0x744c));
	// Synthetic BAR0 with a 256 MiB window and 3 MiB console.
	const uint64_t b = 0x120000000ULL, n = 0x10000000, frame = 3145728;
	auto fits = [](uint64_t bar, uint64_t size, uint64_t base, uint64_t w = 1024,
	               uint64_t h = 768, uint64_t pitch = 4096, uint64_t depth = 32) {
		return !strcmp(n31Check(bar, size, base, w, h, pitch, depth), "geometry fits");
	};
	assert(fits(b,n,b));
	assert(fits(b,n,b+n-frame));
	assert(fits(b,n,b+4096,1920,1080,8192));
	assert(!fits(b,n,b+n-frame+4096));
	assert(!fits(b,n,b-4096));
	assert(!fits(b,n,b+n));
	assert(!fits(b,n,b+2));
	assert(!fits(b,n,b,1024,768,4096,16));
	assert(!fits(b,n,b,1025));
	assert(!fits(b,n,b,0));
	assert(!fits(b,n,b,1,0));
	assert(!fits(b,n,b,1,1,0));
	assert(!fits(b,n,b,1,1,5));
	assert(!fits(b,n,b,1,UINT64_MAX));
	assert(!fits(b,n,b,UINT64_MAX));
	assert(!fits(b,UINT64_MAX,b));
	assert(!fits(b,4095,b,1,1,4));
	assert(!fits(b,0,b));
	return 0;
}
