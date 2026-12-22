/**
 * @file neurax_bsp.h
 * @brief Neurax FPGA CNN Accelerator - Board Support Package
 *
 * Board-level register ABI, accelerator configuration, and FPGA RAM protocol.
 * Low-level UIO discovery, mappings, mSGDMA descriptors, and coherent buffers
 * are implemented by the UIO transport module.
 */

#ifndef NEURAX_BSP_H
#define NEURAX_BSP_H

#include <stddef.h>
#include <stdint.h>

#include "neurax_regs.h"
#include "neurax_ram_layout.h"
#include "../driver/uio/neurax_uio_user.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Convolution parameters written to the accelerator's Conv configuration registers. */
typedef struct {
    uint32_t kernel_size;
    uint32_t stride;
    uint32_t padding;
    uint32_t input_channels;
    uint32_t output_channels;
} neurax_conv_config_t;

/** Pooling parameters written to the accelerator's pooling configuration register. */
typedef struct {
    uint32_t pool_size;
    uint32_t stride;
    uint32_t pool_type;
    uint32_t channels;
} neurax_pool_config_t;

/** Elementwise activation parameters; alpha is a signed Q24.8 value. */
typedef struct {
    uint32_t activation_type;
    uint32_t tensor_size;
    int32_t alpha;
} neurax_activation_config_t;

/** BSP handle combining the UIO transport with the mapped Neurax registers. */
typedef struct {
    neurax_uio_ctx_t transport;
    volatile uint32_t *regs;
} neurax_bsp_t;

/**
 * @brief Initialize UIO resources and map the Neurax register block.
 *
 * This initializes and resets both mSGDMA engines through the transport layer.
 * @param bsp Output BSP context.
 * @return 0 on success, -1 on failure. A failed context must not be used.
 */
int neurax_bsp_init(neurax_bsp_t *bsp);

/** @brief Disable the accelerator, unmap resources, and clear the BSP context. */
void neurax_bsp_deinit(neurax_bsp_t *bsp);

/**
 * @brief Read the read-only magic-ID register using a bridge-only mapping.
 *
 * Unlike neurax_bsp_init(), this probe does not open UIO buffers or reset DMA.
 * @param id Output register value.
 * @return 0 if the register was read, -1 on an invalid argument or mapping error.
 */
int neurax_bsp_read_magic_id(uint32_t *id);

/**
 * @brief Read one 32-bit register by word index.
 * @param bsp Initialized BSP context.
 * @param reg Register index from neurax_regs.h.
 * @return Register value, or UINT32_MAX for an invalid context/index.
 */
uint32_t neurax_reg_read(neurax_bsp_t *bsp, int reg);

/**
 * @brief Write one 32-bit register by word index and issue a memory barrier.
 * @param bsp Initialized BSP context.
 * @param reg Register index from neurax_regs.h.
 * @param value Value to write.
 */
void neurax_reg_write(neurax_bsp_t *bsp, int reg, uint32_t value);

/**
 * @brief Compare REG_READ_ONLY against NEURAX_MAGIC_ID.
 * @param bsp Initialized BSP context.
 * @return 0 if valid, -1 otherwise.
 */
int neurax_check_id(neurax_bsp_t *bsp);

/**
 * @brief Apply the required disable/enable sequence before a new operation.
 *
 * The accelerator is disabled for 1 ms, then enabled and allowed to settle
 * for 1 ms. Configuration registers should be written after this call.
 */
int neurax_bsp_prepare(neurax_bsp_t *bsp);

/**
 * @brief Set the input frame dimensions encoded in REG_CONFIG.
 * @param height Input frame height in pixels.
 * @param width Input frame width in pixels.
 * @return 0 on success, -1 for invalid dimensions or context.
 */
int neurax_set_frame_size(neurax_bsp_t *bsp, uint32_t height, uint32_t width);

/**
 * @brief Validate and write Conv kernel, stride, padding, and channel counts.
 * @param cfg Configuration values; channel counts are limited by the FPGA ABI.
 * @return 0 on success, -1 for an invalid context/configuration.
 */
int neurax_config_conv(neurax_bsp_t *bsp, const neurax_conv_config_t *cfg);

/**
 * @brief Validate and write pooling window, stride, type, and channel count.
 * @param cfg Pooling configuration; type must be one of POOL_* constants.
 * @return 0 on success, -1 for an invalid context/configuration.
 */
int neurax_config_pool(neurax_bsp_t *bsp, const neurax_pool_config_t *cfg);

/**
 * @brief Validate and write activation type, tensor length, and Q24.8 alpha.
 * @param cfg Activation configuration; tensor_size is expressed in elements.
 * @return 0 on success, -1 for an invalid context/configuration.
 */
int neurax_config_activation(neurax_bsp_t *bsp,
                             const neurax_activation_config_t *cfg);

/**
 * @brief Set the batch count; zero is rejected because it performs no work.
 * @param batch_size Number of batches (1 through 255).
 * @return 0 on success, -1 for an invalid context or batch count.
 */
int neurax_set_batch_size(neurax_bsp_t *bsp, uint32_t batch_size);

/**
 * @brief Start an operation and clear the edge-triggered START bit.
 * @param bsp Initialized BSP context.
 * @param operation OP_CONVOLUTION, OP_POOLING, or OP_ACTIVATION.
 * @return 0 if the start pulse was issued, -1 for an invalid context/operation.
 */
int neurax_start(neurax_bsp_t *bsp, uint32_t operation);

/**
 * @brief Poll status until completion, hardware rejection, or timeout.
 * @param bsp Initialized BSP context.
 * @param timeout_us Maximum wait duration in microseconds.
 * @param final_status Optional output containing the last observed status.
 * @param fpga_cycles Optional output for REG_DEBUG_CYCLES on successful completion.
 * @return 0 when STATUS_DONE is set; -1 on error or timeout.
 */
int neurax_wait_done_timeout(neurax_bsp_t *bsp, uint32_t timeout_us,
                             uint32_t *final_status, uint32_t *fpga_cycles);

/** @brief Wait using the BSP's default operation timeout. @param bsp Initialized BSP context. */
int neurax_wait_done(neurax_bsp_t *bsp);

/** @brief Return nonzero when STATUS_BUSY is set. @param bsp Initialized BSP context. */
int neurax_is_busy(neurax_bsp_t *bsp);

/** @brief Return nonzero when STATUS_DONE is set. @param bsp Initialized BSP context. */
int neurax_is_done(neurax_bsp_t *bsp);

/**
 * @brief Reset the FPGA RAM write pointer and upload consecutive raw words.
 *
 * The BSP performs the DATA_SC write-reset request/acknowledgment handshake,
 * then delegates the byte transfer to UIO. No byte swapping or Q24.8 conversion
 * is performed. The transfer starts at RAM word zero.
 * @param bsp Initialized BSP context.
 * @param words Source words to upload.
 * @param word_count Number of 32-bit words; must fit FPGA RAM and the TX buffer.
 * @return 0 on success, -1 on invalid range, handshake, or DMA failure.
 */
int neurax_ram_write_words(neurax_bsp_t *bsp, const uint32_t *words,
                           uint32_t word_count);

/**
 * @brief Read consecutive raw FPGA RAM words into a caller-owned buffer.
 *
 * Large reads are split into mSGDMA-sized chunks. For each chunk the BSP
 * programs DATA_READ, arms the s2m descriptor, starts the FPGA read FSM, waits
 * for both FPGA and DMA completion, and copies words from the coherent RX area.
 * @param bsp Initialized BSP context.
 * @param start_word First RAM word address.
 * @param word_count Number of words to read; the range must fit FPGA RAM.
 * @param destination Output buffer with room for word_count words.
 * @return 0 on success, -1 on invalid range, FPGA/DMA error, or timeout.
 */
int neurax_ram_read_words(neurax_bsp_t *bsp, uint32_t start_word,
                          uint32_t word_count, uint32_t *destination);

/**
 * @brief Reverse the four bytes of a 32-bit word; conversion is caller-controlled.
 * @param value Word to byte-swap.
 * @return The same bits with byte order reversed.
 */
uint32_t neurax_bsp_byte_swap32(uint32_t value);

#ifdef __cplusplus
}
#endif

#endif /* NEURAX_BSP_H */
