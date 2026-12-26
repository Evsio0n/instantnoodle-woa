/* SPDX-License-Identifier: MIT */
/* op8haptic.h -- constants and types of op8haptic.c */
#pragma once

#define GCC_PHYS              0x00100000ULL
#define TLMM_SOUTH            0x0f500000ULL
#define SE11_PHYS             0x00a8c000ULL
#define VOTE_REG              0x52008u
#define VOTES                 (1u << 18 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 25)
#define RCG                   0x183a0u
#define PIN_SDA               60
#define PIN_SCL               61
#define PIN_RESET             72
#define AW_ADDRESS            0x5a
#define GENI_FORCE_DEFAULT    0x020
#define GENI_OUTPUT_CTRL      0x024
#define GENI_CGC_CTRL         0x028
#define GENI_STATUS           0x040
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

/* ---- stage 2: the AW8697 itself (XNU hk_haptic.c configure_aw8697/load_waveforms/a7_start/a7_stop; OnePlus
 * aw8697.c) */
#define A7_SYSINT     0x02
#define A7_SYSINTM    0x03
#define A7_SYSCTRL    0x04
#define A7_GO         0x05
#define A7_WAVSEQ1    0x07
#define A7_WAVSEQ2    0x08
#define A7_WAVLOOP1   0x0f
#define A7_BASE_ADDRH 0x21
#define A7_FIFO_AEH   0x23
#define A7_PWMPRC     0x2d
#define A7_PWMDBG     0x2e
#define A7_BSTCFG     0x34
#define A7_ANADBG     0x35
#define A7_DATDBG     0x39
#define A7_BSTDBG4    0x3a
#define A7_PRLVL      0x3e
#define A7_RAMADDRH   0x40
#define A7_RAMDATA    0x42
#define A7_GLB_STATE  0x46
#define A7_BST_AUTO   0x47
#define A7_TRIM_LRA   0x5b
#define A7_DETCTRL    0x5f
#define A7_ADCTEST    0x66
#define A7_GAIN       0x80
