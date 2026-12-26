# AnathemaGen9: Intel graphics from Skylake to Comet Lake

The part of a graphics driver that talks to the render engine of Intel's 9th generation graphics (6th to 10th generation Core with
UHD/HD/Iris 5xx and 6xx). **It draws real 3D on one real chip, a UHD 630 (8086:3e92), from a Linux live system:** all checks of the core passed, and with Mesa's Vulkan
driver on top compute, textures, depth, blending and a triangle, no colour value off by more than 1 of 255 (`notes/REPORT-3e92-*.txt`). It was far
too slow; since 2026-12-26 the core asks for a clock: about ten times faster, a test picture of a desktop in 6.2 ms. The kext around it never met a real chip, no installation has it,
and nothing in macOS draws with it.

## Written clean room

No Linux code is in here, neither copied nor translated. The core is written from Intel's public manuals. What they leave open was
looked up in Linux by a separate reader, who wrote down facts in their own words (`notes/FACTS.md`, with file and lines); the driver's
writer and the writer of the simulated chip saw only the manuals and the notes, and not each other's work. `notes/RULES.md` has the rules
and a log of who read what.

Whoever works on this: please keep it that way. If you have read i915 or Mesa, don't write hardware code here; ask a question in
`notes/GAPS.md` instead.

## What is here

- `g9.h` the interface, `g9.cpp` the core, `g9_regs.h` registers and commands, each with its page in the manual
- `DESIGN.md` how it works, when memory is given back, what it doesn't do yet
- `tests/run.sh` builds and runs everything in a few seconds: the simulated chip checks itself, then the core runs on three kinds of it
- `g9_proof.h` checks that need only the core, `g9_vfio.cpp` runs them on a real chip from a Linux live system (the IOMMU keeps the chip to the
  program's own memory), `kit-real/` the script and the page for a tester;
  `make-image.sh` makes one USB image from Debian Live with only the test in its menu.
- `accel_g9.cpp` puts the core behind the shared GPU user client (`NVClean/src/accel.h`), `kext/` is the macOS service. Off unless the boot
  argument `anxgen9` is 1 (self test only) or 2 (self test, then the client for root's programs). `notes/CLIENT-WISHES.md`: what the shared
  client would need for a second driver
- `notes/` specification, hardware notes with pages, open questions, sources

## Not done

- **Registers of the execution units, shared local memory and the URB aren't wiped between programs.** One program could see leftovers of
  another. This has to be solved before anybody gets the driver (`notes/SCRUB.md` has what the manuals say about it).
- Caches and the order of writes to memory aren't simulated. Only a real chip shows whether those are right.
- `notes/DRIVER-QUESTIONS.md` and `notes/MODEL-QUESTIONS.md`: what the two writers had to assume.
