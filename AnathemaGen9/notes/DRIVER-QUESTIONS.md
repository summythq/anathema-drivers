# Driver writer: missing or doubtful facts, and what the code does meanwhile

1. INDIRECT_CTX end: HARDWARE 10 reads the page's list as "ends with MI_BATCH_BUFFER_END". skl-vol02c p.1085-1088 shows the name as the
   last row of the *not supported* list. Code: none, the batch is 16 lines padded with NOOP (as FACTS L12).
2. PIPE_CONTROL bit 27 is reserved in the manual, set by FACTS L12 (WaClearSlmSpaceAtContextSwitch). Code sets it. Effect unknown.
3. 2B00h and 91B8h-91C4h: safe values unknown. Code restores what it reads after the first reset.
4. After an active-to-idle entry or an idle EXECLIST_STATUS, is the last context's save complete? The kernel context's ring fields are
   rewritten then. A later save writing the old tail over the new one would end as a hang.
5. Is engine state after a reset the default? The first context inherits it, and no 3D state is programmed (FACTS L13 step 3 does). An
   image with never-programmed state may hold undefined state; so may what firmware left, if the reset keeps it.
6. Does a render reset clear the engine registers? They are all written again. B118h and the chicken bits are written by MMIO.
7. A hang with every client job done but the kernel fence missing: the client's image is kept (restored forced). Corrupt after a reset?
8. 4260h: walk caches and the data port's TLB not stated. Relied on together with the flush at each job's end and the context switch.
9. 4094h: "write by SW clears" bit 0; unclear whether writing 0 or 1. Code writes 0.
10. KBL revision 0 and other revisions not listed count as newest, so A0/B0 rules are skipped on them. Is revision 0 really A0?
11. "UNTIL x" is read as not including x (FACTS L15); the manual tables don't say.
12. FACTS L15 workarounds on E1xxh/E4F0h/7xxxh are taken as context registers; 2580h likewise. If not saved in the image, a reset loses them.
13. After a failed reset, is there any way to stop the chip's memory access? None used (912Ch's effect unknown). Memory is kept.
14. R_PWR_CLK_STATE: written only with more than one slice (manual: GT3/GT4). FACTS L14 writes it on all.
15. GFX_FLSH_CNT on Core parts is in no SKL/KBL volume; written after global entries, then one entry is read back.

## After the run on 3e92 (model writer; one chip)

Answered
- DQ1: the batch without MI_BATCH_BUFFER_END ran, EIR 0.
- DQ3: 2B00h and 91B8h-91C4h read 0 after the start.
- DQ4: the image did not change in the 5 ms after the engine was seen idle.
- DQ6: a render reset does clear engine registers (GFX_MODE, HWS_PGA, 20D4h, 20E0h, B118h, 7004h, 7300h, E4F0h) but not all
  (HWSTAM, IMR, EMR, slot 0, 2B00h).
- DQ12: 2580h, 7014h, 7300h, 7304h, 7034h, E1xxh and E4F0h are all in the saved image (offsets: MODEL-QUESTIONS.md).

In part
- DQ2: bit 27 raises no error; its effect is still unknown.
- DQ5: 7004h, 7300h, E4F0h and B118h come back with other values, taken to be the defaults; 3D state is not covered.
- DQ8: new memory at an old address was seen at once; which of the three means did it is not separated.
- DQ10: a retail 3e92 reads revision 0; whether that is stepping A0 is not shown.
- DQ14: 20C8h reads 0 in a client's batch on this GT2 with nothing written, and jobs run.
- DQ15: global entries written this way worked.

Still open
- DQ7, DQ9 (the fault register stayed 0 throughout, so no clearing was seen), DQ11, DQ13.

16. 20D8h is in no volume here, so the proof "a client's own registers" only reads it: no bit can be chosen as harmless.
17. 7014h has no register page; the proof turns bit 8, which the core sets on some chips and not on others (FACTS L15).
18. Render clock: A024h = D92h enables the up and down logic with its interrupts masked; the thresholds (FACTS L22) are not written, which
    FACTS L19 only infers to be allowed. Does a render reset keep A008h-A168h? Everything is written again.
19. Does "until B0" in kbl-vol16 include B0 for 0581 (83A4h) too, as FACTS L23 says for 9430h? 0581 is left at A0 only.
20. Who sets the master interrupt enable (44200h bit 31)? It gates the display's interrupts as well: setting it delivers whatever display
    sources firmware or the framebuffer driver left enabled, clearing it blocks theirs. So the core only reads it. Without it nothing
    arrives. The owner of the line (kext with the framebuffer driver) has to decide; if the framebuffer driver runs its own service routine
    on the same line, it should follow skl-vol12 p.153-154 (master off, find, clear, master on), which also gives our pending bit a new edge.
21. Does a render engine reset change 44304h-4430Ch? Their page says "Reset: soft". The core disarms before and arms after, either way.
22. Is the engine's IMR (20A8h) in series with the GT IMR (44304h)? Both pages say "masked bits are not reported in the IIR"; both are set.
