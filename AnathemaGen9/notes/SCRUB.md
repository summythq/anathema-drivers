# Clearing registers, SLM and URB between clients on Gen9

Same citation style as HARDWARE.md (page = PDF page). Sources: skl02a, skl02b, skl02d, skl07, kbl07. Nothing here has
been run. No Intel volume here describes a scrub procedure: the sequence and the kernel are assembled from the command
and instruction definitions. Lines marked "(inference)" are not statements of a manual.

## 1. What can be cleared by commands alone

- URB: 3DSTATE_URB_CLEAR writes zero to a range: DW0 791D0000h, DW1 29:16 = number of 256-bit entries, 14:0 = URB
  address bits 19:5 (256-bit units). Temporarily halts execution; not saved by context (skl02a p.245). The 14-bit length
  covers at most 16383 entries (< 512 KB), so larger URBs need several commands (inference).
- SLM and EU registers: no command found. They need a kernel. URB banks and SLM share L3 (SLM off: SLM banks are part of
  URB, skl07 p.751), so what SLM held can be read as URB and the other way round: clear both modes or clear SLM with SLM
  on and URB with SLM off (inference).

## 2. Command sequence (render ring, privileged)

| # | Command | DW0 | Key fields | Source |
|---|---|---|---|---|
| 1 | PIPE_CONTROL: CS stall + RT, depth, DC flush | 7A000004h | required before PIPELINE_SELECT | skl02a p.1065 |
| 2 | PIPE_CONTROL: constant, texture, instruction, state invalidate | 7A000004h | second half of the same rule | p.1065 |
| 3 | 3DSTATE_CC_STATE_POINTERS with valid = 0 | (3D command) | before selecting GPGPU | p.1065 |
| 4 | L3 configuration with SLM: LRI L3CNTLREG (stalling flushes around) | | see HARDWARE 9 and 16.9 | skl07 p.747-749 |
| 5 | PIPELINE_SELECT | 69040302h | 15:8 mask (3 for bits 1:0), 1:0 = 2 GPGPU | p.1065-1067 |
| 6 | STATE_BASE_ADDRESS | 61010011h | 19 DWords: general (DW1-2), surface (4-5), dynamic (6-7), indirect (8-9), instruction (10-11) base, each 63:12 with bit 0 modify, 10:4 MOCS; sizes DW12-15 (31:12, bit 0 modify); bindless DW16-18. CS stall + RT flush first | p.1166 ff. |
| 7 | PIPE_CONTROL CS stall | | stalling pipe control required before VFE | p.624 |
| 8 | MEDIA_VFE_STATE | 70000007h | 9 DWords, below | p.624-630 |
| 9 | MEDIA_STATE_FLUSH | 70040000h | before interface descriptor load | p.603, p.622 |
| 10 | MEDIA_INTERFACE_DESCRIPTOR_LOAD | 70020002h | DW2 16:0 length (32 per entry), DW3 start, relative to dynamic state base, 64-byte aligned | p.603 |
| 11 | GPGPU_WALKER | 7105000Dh | 15 DWords, below | p.487-492 |
| 12 | MEDIA_STATE_FLUSH | 70040000h | after a walker (workarounds 0243/0303); bit 7 flush-to-GO | skl16 p.7 |
| 13 | PIPE_CONTROL CS stall + DC flush, then URB clear, then restore PIPELINE_SELECT 3D with the flush pair | | | |

(DW0 values are computed from the opcode fields on those pages.) MEDIA_CURBE_LOAD (70010002h, p.601) is not needed if
the kernel takes no constants.

MEDIA_VFE_STATE: DW1-2 scratch base (0 if unused), DW1 3:0 per-thread scratch; DW3 31:16 max threads - 1 (EUs x 7 - 1;
GPGPU must use the maximum), 15:8 URB entries (1..128, not 0), bit 7 reset gateway timer; DW4 1:0 slice disable (0 = all);
DW5 31:16 URB entry size (256-bit units), 15:0 CURBE size; (entry size x entries + CURBE + 64) must fit the URB
allocation, halved with SLM; DW6-8 scoreboard (0).

INTERFACE_DESCRIPTOR_DATA (8 DWords, skl02d p.312-316): DW0 31:6 kernel start (from instruction base); DW1 15:0 high;
DW2 bit 18 single program flow, 19 denorm, 16 float mode, exception enables 13, 11, 7; DW3 samplers (0); DW4 binding
table (0: none needed); DW5 31:16 per-thread read length (0), 15:0 read offset; DW6 bit 21 barrier enable, 20:16 SLM
size (7 = 64 KB), bit 15 global barrier (must be 0), 9:0 threads per group (1..threads in a subslice); DW7 cross-thread
length (0).

GPGPU_WALKER: DW1 interface descriptor offset; DW2 indirect length 0; DW3 0; DW4 31:30 SIMD (0 = 8), 21:16 / 13:8 / 5:0
thread depth/height/width maxima, (d+1)(h+1)(w+1) = threads per group; DW5 start X, DW7 X dimension; DW8, DW10 Y; DW11,
DW12 Z; DW13 right mask, DW14 bottom mask (FFh for SIMD8).

## 3. Reaching every hardware thread

- 8 EUs per subslice x 7 threads = 56; 3 subslices per slice; GRF is 128 registers of 256 bits per thread, its own, and
  everything beyond the payload "is not initialized" at thread start (skl07 p.769-770; skl04 p.11). This is why a new
  client's kernel can read old values.
- The walker does not promise any placement. (inference) To occupy every thread: one thread group per subslice with 56
  threads, barrier enabled, so all 56 are resident at once before any of them ends; as many groups as subslices. A group
  with SLM or a barrier stays in one subslice (skl02d p.315). Whether the dispatcher then puts exactly one group on each
  subslice is not stated (GAPS). Fused parts have fewer EUs: take counts from the fuses.
- Barrier message: send to the message gateway (SFID 3), one-register payload, sub-function 100b; M0.2 bits 27:24 and 31
  barrier id (copied from R0.2), then "wait n0" (skl07 p.321, p.323-325; wait opcode 30h, skl02b p.22).

## 4. Thread payload and end of thread

- R0: R0.0 SLM index and URB handle; R0.1, R0.6, R0.7 thread group X, Y, Z; R0.2 barrier id (27:24, 31), 29 barrier
  enable, 28 SLM enable; R0.5 bits 8:0 FFTID (unique per thread) (skl07 p.685-687).
- A root thread ends with a send to the Thread Spawner (SFID 7), message length 1, response 0, EOT set; descriptor
  02000000h; payload is a copy of R0 (skl02d p.596-597). The send with EOT should take its source from r112-r127, the
  destination must be null (skl02a p.1092-1093).

So the kernel first moves r0 to r127, clears r0-r126 and the ARF registers, and sends r127 (which holds only this
thread's own header).

## 5. SLM write

Untyped surface write, data port 1 (SFID DC1 = 1100b), binding table index 254 = SLM, only the data cache port serves
SLM, no bounds check, addresses wrap at 64 KB (kbl07 p.186). Descriptor (skl02a p.1184; skl02d p.547, p.602):
bit 19 header present (0), 18:14 message type 09h, 13:12 SIMD mode (1 = SIMD16, 2 = SIMD8), 11:8 channel mask (0 = RGBA
all written; 0Eh = R only), 7:0 = FEh; 28:25 message length, 24:20 response length 0. Payload: one register of 8 dword
addresses followed by one register per enabled channel for SIMD8 (skl07 p.218): SIMD8 RGBA = length 5, writing 128 bytes
per message, 512 messages for 64 KB. The mask naming on the channel-mask page lists which channels are "included".
(inference) One thread of each group can write the whole 64 KB; SLM size in the descriptor must be 64 KB (7).

## 6. EU instruction encoding (128 bit, uncompacted)

Opcodes (skl02b p.21-23): mov 01h, and 05h, wait 30h, send 31h, sends 33h, nop 7Eh, illegal 00h, add 40h, jmpi 20h.
Layout (skl02d p.171, p.188-212; bit numbers = my composition of the nested structures, verify with a readback kernel):

| Bits | Field | Values |
|---|---|---|
| 6:0 | opcode | |
| 8 | access mode | 0 align1 |
| 10:9 | dependency control | 0 |
| 11 | NibCtrl | 0 |
| 13:12 | QtrCtrl | 0 |
| 15:14 | thread control | 0 |
| 19:16, 20 | predicate, invert | 0 |
| 23:21 | exec size | 000 = 1, 011 = 8, 100 = 16 |
| 27:24 | SFID (send) / condition modifier | 0 for mov |
| 29 | compacted | 0 |
| 31 | saturate | 0 |
| 33:32 | flag register | 0 |
| 34 | mask control | 1 = write all channels (use for clearing) |
| 36:35 | dst register file | 00 ARF, 01 GRF |
| 40:37 | dst type | 0000 UD |
| 42:41 | src0 register file | 01 GRF, 11 immediate |
| 46:43 | src0 type | 0000 UD |
| 52:48 | dst subregister | 0 |
| 60:53 | dst register number | |
| 62:61 | dst horizontal stride | 01 = 1 |
| 63 | dst addressing | 0 direct |
| 68:64 / 76:69 | src0 subregister / register | |
| 81:80 / 84:82 / 88:85 | src0 hstride / width / vstride | register source <8;8,1> = 01b / 011b / 0100b |
| 127:96 | 32-bit immediate (mov with immediate), or for send: bit 127 EOT, 124:96 descriptor | |

- send: extended descriptor bits are scattered over 94:91, 88:85, 83:80, 67:64 (ExDesc 31:16) with SFID in 27:24
  (skl02d p.206). sends (split send) has a second payload register at 51:44 (p.207-208).
- ARF register numbers: bits 7:4 give the type: 0000 null, 0001 a0, 0010 acc, 0011 f (f0, f1); bits 3:0 the number
  (skl07 p.770-771, p.780-781). acc2..acc9 exist (p.776-779) and must be cleared too.
- The VertStride encoding values are on skl02b p.51, width p.52, horizontal stride p.26.

A clearing kernel is then: mov r127<1>:ud r0<8;8,1>:ud; 127 x mov(8) rN<1>:ud 0 {NoMask} for N = 0..126; clear f0, f1,
acc*, a0; (in one designated thread) fill SLM; barrier; end-of-thread send. Each mov(8) UD clears one 256-bit register.

## 7. Not found / open

- State registers (sr0), control (cr0), notification (n0), message and address registers beyond the above: whether they
  carry data between threads is not stated (skl07 p.784 ff.; not read in full).
- Sampler, render and other internal buffers: no kernel or command documented.
- Whether EU_GRF_CLEAR (E550h, kbl02c-al p.591, icl) does this in hardware: no description.
- SIP / exception handling must not be reachable by a client's leftover state (STATE_SIP is per context).
- GPGPU workarounds that touch this sequence: HARDWARE 13b (0245, 0642, 0673, 0794, 0796, 0891 [APL: MEDIA_POOL_STATE in
  the restore batch, apl-vol08 p.6]).
