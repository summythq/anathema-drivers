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
