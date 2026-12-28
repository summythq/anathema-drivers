# Clean room rules for the Gen9 graphics core

Decided 2026-12-25: Anathema's drivers contain no Linux code, whatever its licence, neither copied nor translated.

| Role | May read | Writes |
|---|---|---|
| Coordinator (has read i915 and wrote the withdrawn core) | everything | `RULES.md`, `SPEC.md` (what we need, no hardware facts); starts the others; runs tests |
| Manual reader | Intel's manuals, SPEC.md | `notes/HARDWARE.md`, `notes/GAPS.md` |
| Linux reader | Linux source, `notes/GAPS.md` | `notes/FACTS.md`: answers to the listed gaps only |
| Driver writer | Intel's manuals, SPEC.md, `notes/` | the driver in `` |
| Model writer | Intel's manuals, SPEC.md, `notes/` | the simulated chip; doesn't read the driver |

- Nobody but the coordinator and the Linux reader opens Linux, Mesa, a BSD's copy of i915, or the withdrawn core
  (summythq/anathema-drivers#5, any folder `AnathemaGen9` or `i915`), also not through a web search or from memory: a fact that is
  known "from somewhere" but not found in a manual is a gap and goes to GAPS.md.
- FACTS.md: own words, one entry per gap, with file, version and line range as the source. Register addresses, bit meanings, order,
  delays, affected chips. No code, no pseudocode, no names but Intel's register names from the manuals.
- The coordinator gives the writers no hardware facts and no corrections of them. A doubt about a fact becomes a gap.
- Every hardware fact in the driver names its place: manual volume and page, or the entry in FACTS.md.

## Log

- 2026-12-25 manual reader: HARDWARE.md, GAPS.md, SCRUB.md. Tool log checked : Intel's manuals only. It ran some scripts in a
  shared scratch folder that also holds a copy of i915; it neither listed nor opened that copy.
- 2026-12-25 Linux reader: FACTS.md from Linux v7.4. Compared with the 50 files it fetched: no shared run of 6 words, no names of theirs
  but Intel's workaround names.
- 2026-12-25 coordinator: `g9.h` (interface, no hardware facts). Its shape follows our own Haswell and withdrawn Gen9 cores.
- 2026-12-25 driver writer: g9.cpp, g9_regs.h, DESIGN.md, DRIVER-QUESTIONS.md. Tool log checked: our notes and Intel's manuals only (it wrote
  build output into the shared scratch folder, and read nothing there). Compared: against 49 Linux files no shared run of 16 tokens, one
  of 12 (a plain for loop); against the withdrawn core only calls that g9.h dictates, small loops, and dword positions of Intel's context layout.
- 2026-12-25 model writer: tests/. Tool log checked: 56 calls, our notes and Intel's manuals only, nothing of the driver opened.
- 2026-12-25 first run together: one cause behind nearly all failures (reset twice, FACTS L6 steps 7 and 8), and fairness (now SPEC D1).
- 2026-12-25 coordinator read the driver and planted 45 faults in it. Reported to both writers as behaviour only. Driver: fences moved to a page no
  client can name, an aborted turn always costs its client, a run of our own after every reset. Tests: chips that keep translations or
  save late, odd states at start. The coordinator added two tests (close_across_sleep, batch_ranges) and corrected two waits without a hardware fact,
  and one check of B118h that repeats FACTS L15.
- 2026-12-25 writer of the real-chip program: g9_proof.h, g9_vfio.cpp, kit-real/, tests/proof_test.cpp, tests/test_kit.sh. Tool log checked:
  our files, the notes and Intel's manuals only; Linux's documented vfio interface is used as an operating system interface.

## Origin of what the macOS side builds on (decided 2026-12-25 by the project's coordinator)

- `NVClean/src/uapi/AnathemaGPU.h`, the shared interface, is used as it is on main. Its layout follows nouveau's MIT header, as the file
  itself says. It is existing code; the clean room rule is about new driver code. (Provisional.)
- The Haswell driver isn't a source: no code from it, and no writer reads it. How a start is watched is described to a writer as a
  requirement in the coordinator's own words.
- Mesa is used as a program of others, with its notices. Of the project's Haswell patches for it only 0011 and 0018 may be used for now.
- 2026-12-25 writer of accel_g9 and the kext: accel_g9.*, g9_border.h, kext/, tests/accel_test.cpp, tests/client_test.cpp, tests/host/. Tool log
  checked: our files, the public NVClean sources and Xcode's kernel headers; no Linux, Mesa or Haswell source.
- 2026-12-25 writer of the safe start: start_record.*, kext/start_*, tests/start_test.cpp, tests/store_*, notes/DESKTOP.md. Tool log checked: our files
  and the project's public AnathemaAccel, AnathemaFB, NVClean and Metal sources only.
- 2026-12-25 first run on a real chip (8086:3e92, UHD 630, revision 0, i5-8400): all 11 proofs passed, notes/REPORT-3e92-2026-12-25.txt. The
  report is a source of its own: measured on that one chip.
- 2026-12-25 second run on the same chip: Mesa's Vulkan driver on this core and the shared client, from Linux, in one program. All 11 steps passed
  (notes/REPORT-3e92-pictures-2026-12-25.txt): compute, textures, depth, blending, a triangle; no colour value of the two pictures is off by more
  than 1 of 255 from those of a software renderer. Speed is far too low, cause not known yet.
- 2026-12-26 driver writer (completion interrupt), model writer (its simulated chip and tests), glue writer (the line, pump and clock calls).
  Tool logs checked: our notes and Intel's manuals only; one listing of file names by the glue writer named folders outside, none opened.
