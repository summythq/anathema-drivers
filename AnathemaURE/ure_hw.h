/* Realtek RTL8153 USB 3.0 gigabit Ethernet hardware definitions for AnathemaURE.
 *
 * Derived from OpenBSD's sys/dev/usb/if_urereg.h 1.16, whose register names and values these are; the access
 * sequences that use them are derived from sys/dev/usb/if_ure.c. The two files carry this notice:
 *
 * Copyright (c) 2015, 2016, 2019 Kevin Lo <kevlo@openbsd.org>
 * Copyright (c) 2020 Jonathon Fletcher <jonathon.fletcher@gmail.com>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 * Only the registers the plain RTL8153 (version 0x5c00..0x5c30) path touches are here; the 8152 / 8153B / 8156 /
 * 8157 / 8159 variants and their firmware uploads are not ported. */
#pragma once
#include <stdint.h>

/* a register lives in one of two address spaces, selected by wIndex; reads/writes are always of a 4-byte window,
 * and a write names which of the four bytes it touches with a byte-enable mask also folded into wIndex. */
#define URE_MCU_TYPE_PLA        0x0100
#define URE_MCU_TYPE_USB        0x0000

#define URE_BYTE_EN_DWORD       0xff
#define URE_BYTE_EN_WORD        0x33
#define URE_BYTE_EN_BYTE        0x11
#define URE_BYTE_EN_SIX_BYTES   0x3f

#define URE_REQ_REGS            0x05    /* bRequest for the register file (UR_SET_ADDRESS); dir picks read/write */

#define URE_TIMEOUT             1000

/* PLA registers */
#define URE_PLA_IDR             0xc000
#define URE_PLA_RCR             0xc010
#define URE_PLA_RMS             0xc016
#define URE_PLA_RXFIFO_CTRL0    0xc0a0
#define URE_PLA_RXFIFO_CTRL1    0xc0a4
#define URE_PLA_RXFIFO_CTRL2    0xc0a8
#define URE_PLA_DMY_REG0        0xc0b0
#define URE_PLA_FMC             0xc0b4
#define URE_PLA_TEREDO_CFG      0xc0bc
#define URE_PLA_MAR             0xcd00
#define URE_PLA_BACKUP          0xd000
#define URE_PLA_LED_FEATURE     0xdd92
#define URE_PLA_TEREDO_TIMER    0xd2cc
#define URE_PLA_REALWOW_TIMER   0xd2e8
#define URE_PLA_WDT6_CTRL       0xe428
#define URE_PLA_LWAKE_CTRL_REG  0xe007
#define URE_PLA_GPHY_INTR_IMR   0xe022
#define URE_PLA_TCR0            0xe610
#define URE_PLA_TCR1            0xe612
#define URE_PLA_MTPS            0xe615
#define URE_PLA_TXFIFO_CTRL     0xe618
#define URE_PLA_RSTTALLY        0xe800
#define URE_PLA_CR              0xe813
#define URE_PLA_CRWECR          0xe81c
#define URE_PLA_CONFIG5         0xe822
#define URE_PLA_CONFIG6         0xe90a
#define URE_PLA_PHY_PWR         0xe84c
#define URE_PLA_OOB_CTRL        0xe84f
#define URE_PLA_CPCR            0xe854
#define URE_PLA_MISC_0          0xe858
#define URE_PLA_MISC_1          0xe85a
#define URE_PLA_OCP_GPHY_BASE   0xe86c
#define URE_PLA_SFF_STS_7       0xe8de
#define URE_PLA_PHYSTATUS       0xe908
#define URE_PLA_BOOT_CTRL       0xe004
#define URE_PLA_MAC_PWR_CTRL    0xe0c0
#define URE_PLA_MAC_PWR_CTRL2   0xe0ca
#define URE_PLA_MAC_PWR_CTRL3   0xe0cc
#define URE_PLA_MAC_PWR_CTRL4   0xe0ce

/* USB registers */
#define URE_USB_SSPHYLINK1      0xb426
#define URE_USB_U2P3_CTRL       0xb460
#define URE_USB_CSR_DUMMY1      0xb464
#define URE_USB_CSR_DUMMY2      0xb466
#define URE_USB_CONNECT_TIMER   0xcbf8
#define URE_USB_BURST_SIZE      0xcfc0
#define URE_USB_USB_CTRL        0xd406
#define URE_USB_RX_BUF_TH       0xd40c
#define URE_USB_LPM_CTRL        0xd41a
#define URE_USB_RX_EARLY_AGG    0xd42c
#define URE_USB_RX_EARLY_SIZE   0xd42e
#define URE_USB_PM_CTRL_STATUS  0xd432
#define URE_USB_UPT_RXDMA_OWN   0xd437
#define URE_USB_TOLERANCE       0xd490
#define URE_USB_BMU_RESET       0xd4b0
#define URE_USB_UPS_CTRL        0xd800
#define URE_USB_POWER_CUT       0xd80a
#define URE_USB_MISC_0          0xd81a
#define URE_USB_AFE_CTRL2       0xd824
#define URE_USB_WDT11_CTRL      0xe43c
#define URE_USB_L1_CTRL         0xb45e

/* OCP (PHY) registers, reached through PLA_OCP_GPHY_BASE */
#define URE_OCP_BASE_MII        0xa400
#define URE_OCP_POWER_CFG       0xa430
#define URE_OCP_PHY_STATUS      0xa420
#define URE_OCP_ADC_CFG         0xbc06

/* URE_PLA_RCR */
#define URE_RCR_AAP             0x00000001
#define URE_RCR_APM             0x00000002
#define URE_RCR_AM              0x00000004
#define URE_RCR_AB              0x00000008
#define URE_RCR_ACPT_ALL        (URE_RCR_AAP | URE_RCR_APM | URE_RCR_AM | URE_RCR_AB)

/* URE_PLA_FMC */
#define URE_FMC_FCR_MCU_EN      0x0001
/* URE_PLA_CR */
#define URE_CR_RST              0x10
#define URE_CR_RE               0x08
#define URE_CR_TE               0x04
/* URE_PLA_CRWECR */
#define URE_CRWECR_NORMAL       0x00
#define URE_CRWECR_CONFIG       0xc0
/* URE_PLA_OOB_CTRL */
#define URE_LINK_LIST_READY     0x02
#define URE_NOW_IS_OOB          0x80
/* URE_PLA_MISC_1 */
#define URE_RXDY_GATED_EN       0x0008
/* URE_PLA_SFF_STS_7 */
#define URE_MCU_BORW_EN         0x4000
#define URE_RE_INIT_LL          0x8000
/* URE_PLA_CPCR */
#define URE_CPCR_RX_VLAN        0x0040
/* URE_PLA_TCR0 */
#define URE_TCR0_AUTO_FIFO      0x0080
/* URE_PLA_TCR1 */
#define URE_VERSION_MASK        0x7cf0
/* URE_PLA_MTPS */
#define URE_MTPS_JUMBO          192
/* URE_PLA_RSTTALLY */
#define URE_TALLY_RESET         0x0001
/* URE_PLA_TEREDO_CFG */
#define URE_TEREDO_SEL          0x8000
#define URE_TEREDO_RS_EVENT_MASK 0x00fe
#define URE_OOB_TEREDO_EN       0x0001
/* URE_PLA_WDT6_CTRL */
#define URE_WDT6_SET_MODE       0x0010
/* URE_PLA_LED_FEATURE */
#define URE_LED_MODE_MASK       0x0700
/* URE_PLA_CONFIG6 */
#define URE_LANWAKE_CLR_EN      0x01
/* URE_PLA_LWAKE_CTRL_REG */
#define URE_LANWAKE_PIN         0x80
/* URE_PLA_BOOT_CTRL */
#define URE_AUTOLOAD_DONE       0x0002
/* URE_PLA_MAC_PWR_CTRL3 */
#define URE_PLA_MCU_SPDWN_EN    0x4000
/* URE_PLA_PHYSTATUS */
#define URE_PHYSTATUS_FDX       0x0001
#define URE_PHYSTATUS_LINK      0x0002
#define URE_PHYSTATUS_10MBPS    0x0004
#define URE_PHYSTATUS_100MBPS   0x0008
#define URE_PHYSTATUS_1000MBPS  0x0010

/* URE_PLA_RXFIFO_CTRL* thresholds */
#define URE_RXFIFO_THR1_NORMAL  0x00080002
#define URE_RXFIFO_THR2_NORMAL  0x00a0
#define URE_RXFIFO_THR3_NORMAL  0x0110
#define URE_TXFIFO_THR_NORMAL2  0x01000008

/* URE_USB_U2P3_CTRL */
#define URE_U2P3_ENABLE         0x0001
/* URE_USB_CSR_DUMMY1 */
#define URE_DYNAMIC_BURST       0x0001
/* URE_USB_CSR_DUMMY2 */
#define URE_EP4_FULL_FC         0x0001
/* URE_USB_WDT11_CTRL */
#define URE_TIMER11_EN          0x0001
/* URE_USB_LPM_CTRL */
#define URE_FIFO_EMPTY_1FB      0x30
#define URE_LPM_TIMER_500US     0x0c
#define URE_ROK_EXIT_LPM        0x02
/* URE_USB_AFE_CTRL2 */
#define URE_SEN_VAL_MASK        0xf800
#define URE_SEN_VAL_NORMAL      0xa000
#define URE_SEL_RXIDLE          0x0100
/* URE_USB_POWER_CUT */
#define URE_PWR_EN              0x0001
#define URE_PHASE2_EN           0x0008
/* URE_USB_MISC_0 */
#define URE_PCUT_STATUS         0x0001
/* URE_USB_USB_CTRL */
#define URE_RX_AGG_DISABLE      0x0010
#define URE_RX_ZERO_EN          0x0080
/* URE_USB_BMU_RESET */
#define URE_BMU_RESET_EP_IN     0x01
#define URE_BMU_RESET_EP_OUT    0x02
/* URE_USB_UPS_CTRL */
#define URE_POWER_CUT_BIT       0x0100
/* URE_USB_PM_CTRL_STATUS */
#define URE_RESUME_INDICATE     0x0001

/* URE_OCP_POWER_CFG */
#define URE_EN_ALDPS            0x0004
/* URE_OCP_PHY_STATUS */
#define URE_PHY_STAT_MASK       0x0007
#define URE_PHY_STAT_EXT_INIT   2
#define URE_PHY_STAT_LAN_ON     3
#define URE_PHY_STAT_PWRDN      5
/* URE_OCP_ADC_CFG */
#define URE_EN_EMI_L            0x0040
#define URE_ADC_EN             0x0080
#define URE_CKADSEL_L           0x0100

/* chip version bits decoded from PLA_TCR1 */
#define URE_CHIP_VER_5C00       0x04
#define URE_CHIP_VER_5C10       0x08
#define URE_CHIP_VER_5C20       0x10
#define URE_CHIP_VER_5C30       0x20

/* clause-22 PHY registers (reached as OCP_BASE_MII + reg*2) */
#define MII_BMCR                0x00
#define   BMCR_RESET            0x8000
#define   BMCR_AUTOEN           0x1000
#define   BMCR_STARTNEG         0x0200
#define MII_BMSR                0x01
#define MII_ANAR                0x04
#define   ANAR_10               0x0020
#define   ANAR_10_FD            0x0040
#define   ANAR_TX               0x0080
#define   ANAR_TX_FD            0x0100
#define   ANAR_PAUSE            0x0400
#define   ANAR_ASM_PAUSE        0x0800
#define   ANAR_CSMA             0x0001
#define MII_100T2CR             0x09
#define   GTCR_ADV_1000TFDX     0x0200
#define   GTCR_ADV_1000THDX     0x0100

/* receive descriptor: a 24-byte header precedes each frame in the aggregated bulk-in buffer, and the next header
 * begins at an 8-byte-aligned offset from the frame start. */
#define URE_RX_BUF_ALIGN        8
#define URE_RXHDR_LEN           24
#define URE_RXPKT_LEN_MASK      0x7fff
/* ure_rxpkt.ure_vlan (dword 1) protocol flags */
#define URE_RXPKT_UDP           (1u << 23)
#define URE_RXPKT_TCP           (1u << 22)
#define URE_RXPKT_IPV6          (1u << 20)
#define URE_RXPKT_IPV4          (1u << 19)
/* ure_rxpkt.ure_csum (dword 2) error flags */
#define URE_RXPKT_IPSUMBAD      (1u << 23)
#define URE_RXPKT_UDPSUMBAD     (1u << 22)
#define URE_RXPKT_TCPSUMBAD     (1u << 21)

/* transmit descriptor: an 8-byte header precedes each frame. */
#define URE_TX_BUF_ALIGN        4
#define URE_TXHDR_LEN           8
#define URE_TXPKT_TX_FS         (1u << 31)
#define URE_TXPKT_TX_LS         (1u << 30)
#define URE_TXPKT_LEN_MASK      0xffff
/* ure_txpkt.ure_vlan (dword 1) checksum-offload flags */
#define URE_TXPKT_UDP           (1u << 31)
#define URE_TXPKT_TCP           (1u << 30)
#define URE_TXPKT_IPV4          (1u << 29)

#define URE_8153_RX_BUFSZ       32768
#define URE_TX_BUFSZ            16384
#define ETHER_CRC_LEN           4

// Other devices also use 0bda:8153. Never run this initialization on
// another generation or when the register read returned zero.
static inline unsigned ureRevision(uint16_t version) {
    switch (version & URE_VERSION_MASK) {
    case 0x5c00: return URE_CHIP_VER_5C00;
    case 0x5c10: return URE_CHIP_VER_5C10;
    case 0x5c20: return URE_CHIP_VER_5C20;
    case 0x5c30: return URE_CHIP_VER_5C30;
    default: return 0;
    }
}
