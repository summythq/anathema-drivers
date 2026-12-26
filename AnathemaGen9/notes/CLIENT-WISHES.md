# What the shared user client would need for a second driver

Lines of `NVClean/src/kext/gpuclient.cpp` unless said. Nothing was forked. Only 1 is applied, by `tests/run_accel.sh`, to a copy.

1. **Lost chip: pages go back (line 244, boFree).** `accel.h` gets physical addresses only, so the backend can't pin memory a lost
   chip may still write. Teardown (1308) ignores unmap's error and frees. Smallest change: `int nvc_accel_bo_keep(nvc_accel_bo *)`
   in accel.h (NVIDIA's returns what fits it), and before line 244:
   `if (b->buf && nvc_accel_bo_keep(b->nv)) b->buf->retain();` (the buffer then stays in leftBos and in the account).
   **The kext built from the unchanged file does not have this: after a lost chip, a program that exits gives its pages back.**
2. **Names (kext.h 57, gpuclient 402, 453).** The client is bound to classes NVCleanGPU and NVCleanGPUClient; two drivers can't both
   define them in one kernel. build.sh renames them with `-D`. Smallest change: a macro for both names in kext.h.
3. **A lost channel ends waits as success (line 136, gsync_fence_lost).** SYNC_WAIT returns success for work that failed; only the next
   EXEC says kIOReturnNoDevice. Smallest change: a sync signalled by a lost fence context remembers it and the wait returns an error.
4. **Driver identity (512)** is AGPU_DRIVER_NVCLEAN: an `nvc_accel_getparam` for AGPU_PARAM_DRIVER, and an AGPU_DRIVER_ number for
   Gen9. **519** always sets SURFACE_WRITE_FENCE, though no display of ours waits: take the bit from the backend.
5. **Who may open (446-450)** lets in user 88 and console users. SPEC D3 wants root alone at first: the kext overrides
   newUserClient and checks. Boot args are `nvc_*` (59, 63, 434-437, 450), so NVClean's arguments would also change ours.
6. **Races the thread sanitizer reports** (`tests/tsan.supp`): Chan::lost, ::gone and ::submitted between pollThread and execOn
   (136-137, 1048, 1076-1077), `closing` between teardown (1292) and execOn and gsync_wait (gpusync.cpp 452), and the
   switch of workLog (63, harmless: every thread writes the same value). Smallest: atomics.
7. **The room loop (1069)** does not notice a killed program (accel_g9 works around it in chan_room).
8. **Partial unbind (775)** unmaps the whole binding and maps the rest again: a job running meanwhile on the untouched part can fault
   and lose the connection. Smallest: pass the sub-range to nvc_accel_unmap (accel_g9 takes any range; NVIDIA can't, so a feature of
   the backend).
9. **Video memory assumption (52, 429).** Page tables are charged to "video memory"; a backend without any has to report a made-up
   heap (accel_g9: a sixteenth of memory) or every VM_BIND is refused.
