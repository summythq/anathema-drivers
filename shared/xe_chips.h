// The Intel Xe-LP graphics chips AnathemaXe and AnathemaAccel start on, only with boot-arg anametal. The two Info.plist files name the
// same ids. These are the ten chips Mesa describes as rpl_p (include/pci_ids/iris_pci_ids.h, MIT), so they get the same workarounds there.
//   a7ad  Core 3 100U: the desktop ran on it with this driver
//   the others: NOT TRIED WITH THIS CODE YET. Start with anxeself=7 (README.md)
#pragma once
#include <stdint.h>

static inline bool xeChip(uint16_t vendor, uint16_t device)
{
	static const uint16_t ids[] = {0xa7ad, 0xa7a8, 0xa720, 0xa721, 0xa7a0, 0xa7a1, 0xa7a9, 0xa7aa, 0xa7ab, 0xa7ac};
	if (vendor == 0x8086) for (uint16_t id : ids) if (id == device) return true;
	return false;
}
