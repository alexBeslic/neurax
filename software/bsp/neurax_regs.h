/**
 * @file neurax_regs.h
 * @brief Register ABI and common bit-field helpers for the Neurax FPGA core.
 *
 * Register indices are 32-bit words relative to the Neurax slave base, not
 * byte offsets. Keep the register map and command/status encodings in the BSP;
 * the UIO transport only supplies a mapped MMIO window.
 */
#ifndef NEURAX_BSP_REGS_H
#define NEURAX_BSP_REGS_H

#include <stdint.h>

#define NEURAX_REG_COUNT 16u
#define NEURAX_REG_OFFSET 0x0000u
#define NEURAX_REG_SPAN (NEURAX_REG_COUNT * sizeof(uint32_t))

/** Register indices are 32-bit word offsets within the Neurax register block. */
#define REG_CMD                 0u
#define REG_STATUS              1u
#define REG_CONFIG              2u
#define REG_CONV_CONFIG_0       3u
#define REG_CONV_CONFIG_1       4u
#define REG_POOL_CONFIG         5u
#define REG_ACTIVATION_CONFIG   6u
#define REG_ACTIVATION_ALPHA    7u
#define REG_BATCH_SIZE          8u
#define REG_DATA_SC             9u
#define REG_DATA_READ          10u
#define REG_RESERVED_11        11u
#define REG_RESERVED_12        12u
#define REG_DEBUG_CYCLES       13u
#define REG_RESERVED_14        14u
#define REG_READ_ONLY          15u

#define CMD_ENABLE              (1u << 0)
#define CMD_OP_SELECT_SHIFT     1u
#define CMD_OP_SELECT_MASK      (3u << CMD_OP_SELECT_SHIFT)
#define CMD_START               (1u << 3)

#define OP_CONVOLUTION          0u
#define OP_POOLING              1u
#define OP_ACTIVATION           2u

#define STATUS_DONE             (1u << 4)
#define STATUS_BUSY             (1u << 5)
#define NEURAX_STATUS_ERROR     (1u << 8)

#define POOL_MAX                0u
#define POOL_AVERAGE            1u
#define POOL_MIN                2u
#define POOL_SUM                3u

#define ACT_RELU                0u
#define ACT_SIGMOID             1u
#define ACT_TANH                2u
#define ACT_LINEAR              3u
#define ACT_LEAKY_RELU          4u
#define ACT_ELU                 5u

#define NEURAX_MAGIC_ID         0xCAB00D1Eu

#define NEURAX_DATA_SC_DONE             (1u << 0)
#define NEURAX_DATA_SC_BUSY             (1u << 1)
#define NEURAX_DATA_SC_WR_RESET_REQ     (1u << 2)
#define NEURAX_DATA_SC_WR_RESET_ACK     (1u << 3)
#define NEURAX_DATA_SC_READ_ERROR       (1u << 4)
#define NEURAX_DATA_SC_READ_START       (1u << 31)

#define FRAC_BITS 8u
#define DATA_WIDTH 32u

/** Convert between float and signed Q24.8 (one value per 32-bit word). */
static inline int32_t float_to_q24_8(float value)
{
    const double scaled = (double)value * (double)(1u << FRAC_BITS);
    if (scaled > 2147483647.0)
        return INT32_MAX;
    if (scaled < -2147483648.0)
        return INT32_MIN;
    return (int32_t)scaled;
}

static inline float q24_8_to_float(int32_t value)
{
    return (float)value / (float)(1u << FRAC_BITS);
}

static inline uint32_t neurax_frame_config(uint32_t height, uint32_t width)
{
    return ((height & 0xFFFFu) << 16) | (width & 0xFFFFu);
}

typedef struct {
    volatile uint32_t reg_cmd;
    const volatile uint32_t reg_status;
    volatile uint32_t reg_config;
    volatile uint32_t reg_conv_config_0;
    volatile uint32_t reg_conv_config_1;
    volatile uint32_t reg_pool_config;
    volatile uint32_t reg_activation_config;
    volatile uint32_t reg_activation_alpha;
    volatile uint32_t reg_batch_size;
    volatile uint32_t reg_data_sc;
    volatile uint32_t reg_data_read;
    volatile uint32_t reg_reserved_11;
    volatile uint32_t reg_reserved_12;
    const volatile uint32_t reg_debug_cycles;
    volatile uint32_t reg_reserved_14;
    const volatile uint32_t reg_read_only;
} neurax_reg_t;

/**
 * @brief Pack a DATA_READ command register value.
 * @param start First RAM word address in bits [15:0].
 * @param count Number of words in bits [31:16]; zero and overflowing ranges fail.
 * @param packed Output encoded register value.
 * @return 0 on success, -1 for an invalid argument or range.
 */
static inline int neurax_data_read_pack(uint32_t start, uint32_t count,
                                        uint32_t *packed)
{
    if (!packed || start > 0xFFFFu || count == 0 || count > 0xFFFFu ||
        count > 0x10000u - start)
        return -1;
    *packed = (count << 16) | start;
    return 0;
}

#endif /* NEURAX_BSP_REGS_H */
