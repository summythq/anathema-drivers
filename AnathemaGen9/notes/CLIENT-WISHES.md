# What the shared user client would need for a second driver

Lines of `NVClean/src/kext/gpuclient.cpp` unless said. Nothing was forked. 1 and the two patches (3, 4) are applied by
`src/tests/run_accel.sh` to a copy. **The kext is built from the unchanged files.**

1. **Lost chip: pages go back (line 244, boFree).** `accel.h` gets physical addresses only, so the backend can't pin memory a lost
   chip may still write. Teardown (1308) ignores unmap's error and frees. Smallest change: `int nvc_accel_bo_keep(nvc_accel_bo *)`
   in accel.h (NVIDIA's returns what fits it), and before line 244:
   `if (b->buf && nvc_accel_bo_keep(b->nv)) b->buf->retain();` (the buffer then stays in leftBos and in the account).
   **The kext built from the unchanged file does not have this: after a lost chip, a program that exits gives its pages back.**
2. **Names (kext.h 57, gpuclient 402, 453).** The client is bound to classes NVCleanGPU and NVCleanGPUClient; two drivers can't both
   define them in one kernel. build.sh renames them with `-D`. Smallest change: a macro for both names in kext.h.
3. **A lost channel ends waits as success (line 136, gsync_fence_lost; SPEC D12).** Smallest change, as a patch in
   `tests/client-wishes/0002-sync-wait-after-loss.patch`: after a successful gsync_wait, syncWait asks the backend for
   AGPU_PARAM_DEVICE_LOST (0x125, new in AnathemaGPU.h) and answers kIOReturnNoDevice; a backend that has no such parameter is as
   before. The same patch closes a second hole: chanDestroy takes the channel from the poller and then destroys its fence context,
   which drops points not yet signalled, so a wait on work of a freed (or closed) channel never ended. Not covered: a wait by
   *another* connection on a shared sync of a lost channel still returns success (that needs the sync itself to remember).
4. **Driver identity (512)** is AGPU_DRIVER_NVCLEAN: `tests/client-wishes/0001-driver-from-backend.patch` asks the backend
   first (accel_g9 says 9, SPEC D11). **519** always sets SURFACE_WRITE_FENCE, though no display of ours waits: take the bit from the
   backend.
5. **Who may open (446-450)** lets in user 88 and console users. SPEC D3 wants root alone at first: the kext overrides
   newUserClient and checks. Boot args are `nvc_*` (59, 63, 434-437, 450), so NVClean's arguments would also change ours.
6. **Races the thread sanitizer reports** (`src/tests/tsan.supp`): Chan::lost, ::gone and ::submitted between pollThread and execOn
   (136-137, 1048, 1076-1077), `closing` between teardown (1292) and execOn and gsync_wait (gpusync.cpp 452), and the
   switch of workLog (63, harmless: every thread writes the same value). Smallest: atomics.
7. **The room loop (1069)** does not notice a killed program (accel_g9 works around it in chan_room).
8. **Partial unbind (775)** unmaps the whole binding and maps the rest again: a job running meanwhile on the untouched part can fault
   and lose the connection. Smallest: pass the sub-range to nvc_accel_unmap (accel_g9 takes any range; NVIDIA can't, so a feature of
   the backend).
9. **Video memory assumption (52, 429).** Page tables are charged to "video memory"; a backend without any has to report a made-up
   heap (accel_g9: a sixteenth of memory) or every VM_BIND is refused.
