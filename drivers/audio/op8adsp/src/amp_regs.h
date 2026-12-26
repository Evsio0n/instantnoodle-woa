/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (instantnoodle_speaker.c, instantnoodle_i2c.c). Modified
 * 2026-12-02 to 2026-12-24; see NOTICE.md and LICENSES/APSL-2.0.txt. */
/* amp_regs.h -- registers and constants of amp.c */
#pragma once

#define GCC_PHYS              0x00100000ULL
#define TLMM_SOUTH            0x0f500000ULL
#define TLMM_NORTH            0x0f900000ULL
#define SE15_PHYS             0x00884000ULL
#define VOTE_REG              0x52010u
#define VOTES                 (1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 5)
#define RCG                   0x1e140u
#define PIN_SDA               44
#define PIN_SCL               45
#define PIN_RESET34           91
#define PIN_RESET35           99
#define GENI_FORCE_DEFAULT    0x020
#define GENI_OUTPUT_CTRL      0x024
#define GENI_CGC_CTRL         0x028
#define GENI_SER_M_CLK_CFG    0x048
#define GENI_IF_DISABLE_RO    0x064
#define GENI_FW_REVISION_RO   0x068
#define GENI_CLK_SEL          0x07c
#define GENI_BYTE_GRAN        0x254
#define GENI_DMA_MODE_EN      0x258
#define GENI_TX_PACKING_CFG0  0x260
#define GENI_TX_PACKING_CFG1  0x264
#define I2C_TX_TRANS_LEN      0x26c
#define I2C_RX_TRANS_LEN      0x270
#define I2C_SCL_COUNTERS      0x278
#define GENI_RX_PACKING_CFG0  0x284
#define GENI_RX_PACKING_CFG1  0x288
#define GENI_M_CMD0           0x600
#define GENI_M_CMD_CTRL       0x604
#define GENI_M_IRQ_STATUS     0x610
#define GENI_M_IRQ_EN         0x614
#define GENI_M_IRQ_CLEAR      0x618
#define GENI_S_IRQ_EN         0x644
#define GENI_S_IRQ_CLEAR      0x648
#define GENI_TX_FIFO          0x700
#define GENI_RX_FIFO          0x780
#define GENI_RX_FIFO_STATUS   0x804
#define GENI_TX_WATERMARK     0x80c
#define GENI_RX_WATERMARK     0x810
#define GENI_RX_RFR_WATERMARK 0x814
#define SE_DMA_TX_IRQ_CLR     0xc44
#define SE_DMA_RX_IRQ_CLR     0xd44
#define SE_GSI_EVENT_EN       0xe18
#define SE_IRQ_EN             0xe1c
#define SE_HW_PARAM_0         0xe24
#define SE_DMA_GENERAL_CFG    0xe30
#define M_CMD_DONE            (1u << 0)
#define M_CMD_OVERRUN         (1u << 1)
#define M_ILLEGAL_CMD         (1u << 2)
#define M_CMD_FAILURE         (1u << 3)
#define M_CMD_CANCEL          (1u << 4)
#define M_CMD_ABORT           (1u << 5)
#define M_GP_IRQ_1            (1u << 10)
#define M_GP_IRQ_3            (1u << 12)
#define M_GP_IRQ_4            (1u << 13)
#define M_RX_FIFO_WATERMARK   (1u << 26)
#define M_RX_FIFO_LAST        (1u << 27)
#define M_TX_FIFO_WATERMARK   (1u << 30)
#define M_COMMON_IRQS         (0x7eu | 1u << 22 | 1u << 23 | 1u << 24 | 1u << 25 | 1u << 28 | 1u << 29)
#define S_COMMON_IRQS         (0x3eu | 0x3e00u | 1u << 24 | 1u << 25)
#define M_ERRORS              (M_CMD_OVERRUN | M_ILLEGAL_CMD | M_CMD_FAILURE | M_GP_IRQ_1 | M_GP_IRQ_3 | M_GP_IRQ_4)
#define OP_I2C_WRITE          1u
#define OP_I2C_READ           2u
#define STOP_STRETCH          (1u << 2)
#define SLV_ADDR_SHIFT        9

/* ---- registers and NXP bit fields ([15:8] register, [7:4] lowest bit, [3:0] width - 1) ---- */
#define BF_PWDN        0x0000
#define BF_I2CR        0x0010
#define BF_AMPE        0x0030
#define BF_MANSCONF    0x0120
#define BF_AUDFS       0x0203
#define BF_FRACTDEL    0x0255
#define BF_CLKS        0x1170
#define BF_MANSTATE    0x1433
#define BF_RST         0x9000
#define REG_REV        0x03
#define REG_KEY_HIDDEN 0x0f
#define REG_KEY1       0xa0
#define REG_KEY2       0xa1
#define REG_KEY1_XOR   0xfb

/* ---- the container C:\op8\adsp\tfa98xx.cnt (the phone's own /vendor/firmware/tfa98xx.cnt) ---- */
#define DSC_PROFILE     1
#define DSC_REGISTER    2
#define DSC_FILE        4
#define DSC_PATCH       5
#define DSC_BITFIELD    16
#define DSC_DEFAULT     17
#define DSC_NO_INIT     24
#define CONTAINER_INDEX 46

/* Routes: the amplifier at 0x34 drives the earpiece. Android's "handset" path is that chip alone with the container's
   profile "receiver", against both chips with "speaker" for everything else. The two profiles set the same few bit
   fields to opposite values (the boost converter off and another gain for the earpiece); they are written with the chip
   in powerdown, as NXP's driver changes a profile. The fields of both are remembered at the set-up; AmpStart()
   writes the wanted ones while both chips are down, and leaves 0x35 down for the earpiece. A write that fails holds
   both in reset.
   Hands-free is a call on both speakers: a call's sound does not pass the guard (the DSP mixes it in after it), so both
   chips get the earpiece profile's fields; 0x35 only those its own "speaker" profile also sets, which put it back. */
#define FIELDS_CHIP1   2u /* (a slot of RouteFields: 0x35's own "speaker" profile) */
#define PROFILE_FIELDS 8u
#define BF_DCA         0x0040 /* the boost converter */
#define BF_TDMSPKG     0x6163 /* the gain */
