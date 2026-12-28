// Registers, bits and command encodings the core uses. "FACTS Ln" is notes/FACTS.md, "HW n" notes/HARDWARE.md section n; other names are
// Intel's volumes (name p.page of the PDF).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace g9r {

// force wake: request/acknowledge pairs, masked writes (FACTS L5; skl-vol13 p.4)
constexpr uint32_t FW_REQ[3] = {0xA188, 0xA270, 0xA278};		// GT, media, render
constexpr uint32_t FW_ACK[3] = {0x130044, 0x0D88, 0x0D84};
constexpr uint32_t FW_SET = 0x00010001, FW_CLEAR = 0x00010000, FW_ALL_CLEAR = 0xFFFF0000;	// bit 0 is ours (FACTS L5)
// WaRsForcewakeAddDelayForAck (FACTS L5)
constexpr uint32_t FW_SPARE_SET = 0x80008000, FW_SPARE_CLEAR = 0x80000000, FW_SPARE = 0x8000;

// render command streamer
constexpr uint32_t HWS_PGA = 0x2080;			// skl-vol02c p.971
constexpr uint32_t HWSTAM = 0x2098;			// HW 8
constexpr uint32_t IMR = 0x20A8;			// HW 8
constexpr uint32_t EIR = 0x20B0, EMR = 0x20B4;		// skl-vol02c p.582-587
constexpr uint32_t MI_MODE = 0x209C;			// skl-vol02c p.452-455
constexpr uint32_t MI_MODE_STOP = 0x01000100, MI_MODE_RUN = 0x01000000;
constexpr uint32_t MI_MODE_STOP_BIT = 1u << 8, MI_MODE_IDLE = 1u << 9;
constexpr uint32_t GFX_MODE = 0x229C;			// skl-vol02c p.918-920
constexpr uint32_t GFX_MODE_EXECLIST = 0x80018000;	// execlist enable on, privilege check disable (bit 0) off
constexpr uint32_t RESET_CTRL = 0x20D0;			// skl-vol02c p.766-767; bit 2: FACTS L6
constexpr uint32_t RESET_REQUEST = 0x00010001, RESET_RELEASE = 0x00010000, RESET_CAT_CLEAR = 0x00040004;
constexpr uint32_t RESET_READY = 1u << 1, RESET_CAT = 1u << 2;
constexpr uint32_t GDRST = 0x941C, GDRST_RENDER = 1u << 1;	// skl-vol02c p.781-783
constexpr uint32_t ELSP = 0x2230;			// skl-vol02c p.639-640
constexpr uint32_t EXECLIST_STATUS = 0x2234;		// skl-vol02c p.636-638
constexpr uint32_t EXECLIST_BUSY = 0xC018;		// active element 15:14, list valid 4:3
constexpr uint32_t CSB_PTR = 0x23A0, CSB_PTR_RESET = 0xFFFF0505;	// FACTS L3
constexpr uint32_t FORCE_TO_NONPRIV = 0x24D0, NOPID = 0x2094;	// 12 registers, default NOPID (skl-vol02c p.674-679)

// reported timestamp, 36 bits (skl-vol02c, "Reported Timestamp Count"). Its frequency, FACTS L17: no volume here defines the tick
constexpr uint32_t CLOCK_SOURCE = 0xA26C;		// bit 0: divide logic instead of the 24 MHz crystal; 2:1: the crystal's shift
constexpr uint32_t CLOCK_DIVIDE = 0x44074;		// 9:0 and 15:12
constexpr uint32_t TIMESTAMP_LO = 0x2358, TIMESTAMP_HI = 0x235C;
// the one register opened to clients (SPEC D10)
constexpr uint32_t CLIENT_CHICKEN = 0x7014;

// render clock (FACTS L19, L20). The request and status fields are bits 31:23 in steps of 50/3 MHz; no Gen9 volume has these registers
constexpr uint32_t CLOCK_ASK = 0xA008, CLOCK_ASK_VIDEO = 0xA00C, CLOCK_NOW = 0xA01C;
constexpr uint32_t CLOCK_CONTROL = 0xA024, CLOCK_CONTROL_ON = 0x00000D92;
constexpr uint32_t CLOCK_HYSTERESIS = 0xA070, CLOCK_HYSTERESIS_VALUE = 0x0A;
constexpr uint32_t CLOCK_INTERRUPTS = 0xA168, CLOCK_INTERRUPTS_MASKED = 0x7FFFFFFF;	// the hardware's own up and down logic isn't used
constexpr uint32_t CLOCK_LIMITS = 0x145998;		// 7:0 highest, 15:8 efficient, 23:16 lowest, in 50 MHz units; no force wake
constexpr uint32_t CLOCK_LIMIT_SANE = 60;		// 3 GHz: anything above is not a limit
// power controller mailbox (FACTS L20, L21), for the ring clock table only
constexpr uint32_t PCODE_BOX = 0x138124, PCODE_DATA = 0x138128, PCODE_DATA1 = 0x13812C;
constexpr uint32_t PCODE_BUSY = 0x80000000, PCODE_STATUS = 0xFF, PCODE_RING_TABLE = 0x08;

// completion interrupt (SPEC D19): GT interrupt 0, bits 15:0 the render engine's, 31:16 the blitter's (skl-vol02c-al p.943,
// kbl-vol02c-al p.952). ISR, IMR (1 = masked), IIR (sticky, write 1 to clear, keeps a second event: skl-vol12 p.153), IER. They need no
// force wake (FACTS L5). The master control at 44200h is the display's too and is only ever read (skl-vol02c-mz p.35-37)
constexpr uint32_t GT0_IMR = 0x44304, GT0_IIR = 0x44308, GT0_IER = 0x4430C;
constexpr uint32_t MASTER_INT = 0x44200, MASTER_INT_ENABLE = 1u << 31;
constexpr uint32_t GT0_OTHERS = 0xFFFF0000, GT0_RENDER = 0x0000FFFF;
constexpr uint32_t IRQ_NOTIFY = 1u << 4, IRQ_CONTEXT_SWITCH = 1u << 8;	// PIPE_CONTROL notify; the list left or changed
constexpr uint32_t IRQ_OURS = IRQ_NOTIFY | IRQ_CONTEXT_SWITCH;		// not the user interrupt, which a batch can raise at will

// global
constexpr uint32_t FAULT_REG = 0x4094;			// skl-vol02c p.106
constexpr uint32_t TLB_CTRL = 0x4260;			// skl-vol02c p.741
constexpr uint32_t PAT_LO = 0x40E0, PAT_HI = 0x40E4;	// FACTS L10
constexpr uint32_t PAT_LO_VALUE = 0x00030907, PAT_HI_VALUE = 0x3B2B1B0B;
constexpr uint32_t GFX_FLSH_CNT = 0x101008;		// apl-vol02b p.268; FACTS L9
constexpr uint32_t FUSE2 = 0x9120;			// skl-vol02c p.428: slices 27:25, subslice disable 23:20
constexpr uint32_t EU_DISABLE = 0x9134;			// skl-vol02c p.423-425: one register per slice, a byte per subslice
constexpr uint32_t STEER = 0x0FDC;			// FACTS L14 (WaProgramMgsrForCorrectSliceSpecificMmioReads)

// status page (skl-vol02d p.281-285), dword offsets
constexpr uint32_t HWSP_CSB = 16, HWSP_CSB_LAST = 31, CSB_ENTRIES = 6;
constexpr uint32_t CSB_ACTIVE_TO_IDLE = 1u << 3;	// skl-vol02d p.134-135

// context descriptor (skl-vol02d p.130-133)
constexpr uint64_t DESC_VALID = 1u << 0, DESC_FORCE_PD = 1u << 1, DESC_FORCE_RESTORE = 1u << 2;
constexpr uint64_t DESC_LEGACY_48 = 3u << 3, DESC_PRIVILEGE = 1u << 8;

// context image: page 0 is the per-process status page, the ring context follows (HW 4); size: FACTS L2
constexpr uint32_t IMAGE_PAGES = 22;
constexpr uint32_t PPHWSP_SCRATCH = 0xD0;		// bytes; FACTS L9, L12
// dword offsets in the ring context (skl-vol07 p.57-58); each names the value, the register offset is the dword before
constexpr uint32_t CTX_LRI1 = 0x01, CTX_LRI2 = 0x21, CTX_LRI3 = 0x41;
constexpr uint32_t CTX_LRI1_VALUE = 0x1100101B, CTX_LRI2_VALUE = 0x11001011, CTX_LRI3_VALUE = 0x11000001;
constexpr uint32_t CTX_CONTROL = 0x03, CTX_HEAD = 0x05, CTX_TAIL = 0x07, CTX_START = 0x09, CTX_RING_CTL = 0x0B;
constexpr uint32_t CTX_PER_CTX = 0x19, CTX_INDIRECT = 0x1B, CTX_INDIRECT_OFFSET = 0x1D, CTX_TIMESTAMP = 0x23;
constexpr uint32_t CTX_PDP0_HI = 0x31, CTX_PDP0_LO = 0x33, CTX_PWR_CLK = 0x43;
constexpr uint32_t CTX_MI_MODE_REG = 0x54, CTX_END = 0xAA;	// FACTS L1
struct CtxReg { uint32_t dw, reg; };
constexpr CtxReg CTX_REGS[] = {
	{0x02, 0x2244}, {0x04, 0x2034}, {0x06, 0x2030}, {0x08, 0x2038}, {0x0A, 0x203C}, {0x0C, 0x2168}, {0x0E, 0x2140},
	{0x10, 0x2110}, {0x12, 0x211C}, {0x14, 0x2114}, {0x16, 0x2118}, {0x18, 0x21C0}, {0x1A, 0x21C4}, {0x1C, 0x21C8},
	{0x22, 0x23A8}, {0x24, 0x228C}, {0x26, 0x2288}, {0x28, 0x2284}, {0x2A, 0x2280}, {0x2C, 0x227C}, {0x2E, 0x2278},
	{0x30, 0x2274}, {0x32, 0x2270}, {0x42, 0x20C8},
};
constexpr uint32_t CTX_CONTROL_FIRST = 0x000F0009, CTX_CONTROL_RESTORE = 0x000F0008;	// bit 3: no switch on a wait (FACTS L1)
constexpr uint32_t INDIRECT_OFFSET_DEFAULT = 0x980;	// skl-vol02c p.1057-1058

// commands (skl-vol02a)
constexpr uint32_t MI_BATCH_BUFFER_END = 0x0Au << 23;			// p.924
constexpr uint32_t MI_LOAD_REGISTER_IMM = 0x22u << 23;			// p.958-959; length 2n-1
constexpr uint32_t MI_BATCH_BUFFER_START_PPGTT = (0x31u << 23) | (1u << 8) | 1;	// p.926-930
constexpr uint32_t PIPE_CONTROL = 0x7A000004;				// p.1057-1064
constexpr uint32_t PC_DEPTH_FLUSH = 1u << 0, PC_STATE_INV = 1u << 2, PC_CONST_INV = 1u << 3, PC_VF_INV = 1u << 4;
constexpr uint32_t PC_NOTIFY = 1u << 8;
constexpr uint32_t PC_DC_FLUSH = 1u << 5, PC_FLUSH_ENABLE = 1u << 7, PC_TEXTURE_INV = 1u << 10, PC_INSTR_INV = 1u << 11;
constexpr uint32_t PC_RT_FLUSH = 1u << 12, PC_WRITE_IMM = 1u << 14, PC_TLB_INV = 1u << 18, PC_CS_STALL = 1u << 20;
constexpr uint32_t PC_STORE_INDEX = 1u << 21, PC_GGTT = 1u << 24;
constexpr uint32_t PC_L3_CLEAR_SLM = 1u << 27;		// reserved in the manual; FACTS L12 (WaClearSlmSpaceAtContextSwitch)

// Cache tables, MOCS (SPEC D14). Both lie in the render context image (skl-vol07 p.60-63) and neither is writable from a client's batch
// (skl-vol06 p.45-47). Programs use entries 0 (uncached), 1 (the page table decides about the last level cache) and 2 (write-back);
// every other entry is like 0, except those the manual reserves for the hardware, which stay as the chip has them: 62 and 63 of the
// LLC table (skl-vol05 p.156), only 63 of the L3 one (p.154).
constexpr uint32_t MOCS_LLC = 0xC800, MOCS_LLC_ENTRIES = 64;		// one per register (skl-vol05 p.156-158, kbl-vol05 p.158-160)
constexpr uint32_t MOCS_L3 = 0xB020, MOCS_L3_REGS = 32;			// two 16 bit entries per register (skl-vol05 p.154-155)
constexpr uint32_t MOCS_LLC_SET = 62;					// registers written whole
constexpr uint32_t MOCS_L3_LAST = MOCS_L3 + 4 * 31;			// entry 62 low, the reserved 63 high

// LLC/eLLC control. 1:0 cacheability: 00 from the page table, 01 uncached, 11 write-back. 3:2 target: 10 LLC and eLLC, 00 for the
// uncached ones. 5:4 age: 11 is age 3, which stays longest; 00 for the uncached ones. 6 allocate on miss: 0. 7 reverse skip and
// 10:8 skip caching: 0 (WaDisableSkipCaching, FACTS L15). 13:11 fault mode: 000, the only one. 14 snoop: 0, "should NOT" be set on
// client parts. 16:15 class of service: 00, as the private PAT says.
constexpr uint32_t mocsLlc(uint32_t i) {
	return i == 1 ? (0u << 0) | (2u << 2) | (3u << 4) : i == 2 ? (3u << 0) | (2u << 2) | (3u << 4) : (1u << 0);
}
// L3 control. 0 skip caching enable and 3:1 its address bits: 0 (WaDisableSkipCaching). 5:4 cacheability: 01 uncached, 11 write-back.
constexpr uint32_t mocsL3(uint32_t i) { return i == 1 || i == 2 ? 3u << 4 : 1u << 4; }
constexpr uint32_t mocsL3Reg(uint32_t n) { return mocsL3(2 * n) | (mocsL3(2 * n + 1) << 16); }	// the even entry in the low half

// page tables: global entries are present + address (skl-vol05 p.89); per process: HW 6, FACTS L10
constexpr uint64_t PTE_PRESENT = 1u << 0, PTE_WRITE = 1u << 1;
constexpr uint64_t PTE_UNCACHED = (1u << 3) | (1u << 4);	// PWT, PCD: PAT entry 3
constexpr uint64_t PTE_CACHED = 1u << 7;			// PAT: entry 4
constexpr uint64_t HAW_LIMIT = 1ull << 39;			// skl-vol04 p.11

// L3SQCREG4 (skl-vol02c p.1118): reset value 40400000h; with FACTS L15's bit 21 set and bit 22 clear
constexpr uint32_t L3SQCREG4 = 0xB118;
constexpr uint32_t L3SQCREG4_OURS = 0x40200000, L3SQCREG4_FLUSH = 0x40600000;	// FACTS L12
// client-writable and not in the context image (skl-vol06 p.48-51, skl-vol07 p.58-66)
constexpr uint32_t LOOSE_REGS[5] = {0x2B00, 0x91B8, 0x91BC, 0x91C0, 0x91C4};

}
