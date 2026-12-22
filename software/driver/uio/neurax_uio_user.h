/**
 * @file neurax_uio_user.h
 * @brief Low-level userspace transport for Neurax's UIO-backed mSGDMA.
 *
 * This layer owns Linux resources and DMA descriptors only. It does not know
 * FPGA register indices, RAM addresses, DATA_SC handshakes, or byte order;
 * those policies are implemented by the BSP.
 */
#ifndef NEURAX_UIO_USER_H
#define NEURAX_UIO_USER_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "msgdma_uio.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Resources acquired by the UIO transport initializer. */
typedef struct neurax_uio_ctx {
    /** File descriptor for /dev/mem, or -1 when not open. */
    int fd_mem;
    /** Virtual base of the mapped Lightweight H2F bridge. */
    void *lw_base;
    /** m2s DMA CSR block (HPS memory to FPGA stream). */
    volatile struct msgdma_reg *m2s;
    /** s2m DMA CSR block (FPGA stream to HPS memory). */
    volatile struct msgdma_reg *s2m;

    /** UIO device descriptor, or -1 when the bridge-only mode is used. */
    int fd_uio;
    /** CPU mapping of the coherent HPS-to-FPGA transfer buffer. */
    void *tx_buf;
    /** CPU mapping of the coherent FPGA-to-HPS transfer buffer. */
    void *rx_buf;
    /** Physical address used as an m2s descriptor source. */
    uintptr_t tx_phys;
    /** Physical address used as an s2m descriptor destination. */
    uintptr_t rx_phys;
} neurax_uio_ctx_t;

/**
 * @brief Acquire the bridge, UIO device, and coherent DMA mappings.
 *
 * The UIO device is found by its sysfs name; both DMA engines are reset after
 * mappings are established. Use neurax_uio_deinit() for cleanup, including
 * after a failed initialization.
 * @param ctx Output context to initialize.
 * @return 0 on success, -1 on failure.
 */
int neurax_uio_init(neurax_uio_ctx_t *ctx);

/**
 * @brief Map /dev/mem's Lightweight H2F bridge without initializing DMA.
 *
 * Intended for read-only register probes such as the magic-ID utility. Does
 * not open /dev/uio*, map DMA buffers, or reset either DMA engine.
 * @param ctx Output context to initialize.
 * @return 0 on success, -1 on failure.
 */
int neurax_uio_open_bridge(neurax_uio_ctx_t *ctx);

/** @brief Unmap acquired resources, close descriptors, and clear the context. */
void neurax_uio_deinit(neurax_uio_ctx_t *ctx);

/**
 * @brief Get a volatile MMIO pointer for a checked bridge-relative range.
 * @param ctx Initialized transport context.
 * @param offset Byte offset from the mapped LW bridge base.
 * @param length Requested byte length; must fit inside LW_BRIDGE_SPAN.
 * @return Pointer into the mapping, or NULL for an invalid/unmapped range.
 */
volatile void *neurax_uio_mmio(neurax_uio_ctx_t *ctx, uint32_t offset,
                               size_t length);

/**
 * @brief Copy bytes to the coherent TX buffer and submit m2s descriptors.
 *
 * Large transfers are split into MSGDMA_MAX_TRANSFER_BYTES descriptors. The
 * call blocks until the DMA is idle or times out; it sends raw bytes and does
 * not issue the FPGA RAM write-pointer reset handshake.
 * @param ctx Fully initialized context.
 * @param src Source bytes to copy to the coherent TX buffer.
 * @param length Number of source bytes (must fit the DMA buffer).
 * @return Original byte count on success, -1 on validation, DMA, or timeout error.
 */
ssize_t neurax_uio_dma_write(neurax_uio_ctx_t *ctx,
                             const void *src, size_t length);

/**
 * @brief Queue one s2m descriptor targeting a range in the coherent RX buffer.
 *
 * This only arms the DMA; the BSP must separately trigger the FPGA read
 * protocol and poll neurax_uio_dma_read_status() for completion.
 * @param ctx Fully initialized context.
 * @param rx_offset Destination byte offset inside the RX mapping.
 * @param length Transfer size in bytes; aligned and no larger than the mSGDMA limit.
 * @return 0 once the descriptor is accepted, -1 on invalid range or timeout.
 */
int neurax_uio_dma_read_arm(neurax_uio_ctx_t *ctx,
                            size_t rx_offset, size_t length);

/**
 * @brief Snapshot s2m CSR status, FIFO fill level, and response fill level.
 * @param ctx Initialized context.
 * @param status Optional destination for CSR status bits.
 * @param fill_level Optional destination for data/descriptor FIFO fill levels.
 * @param response_fill Optional destination for response FIFO fill level.
 * @return 0 on success, -1 if the context has no s2m mapping.
 */
int neurax_uio_dma_read_status(neurax_uio_ctx_t *ctx,
                               uint32_t *status, uint32_t *fill_level,
                               uint32_t *response_fill);

/** @brief Return the coherent RX mapping, or NULL if it is not initialized. */
void *neurax_uio_rx_buffer(neurax_uio_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* NEURAX_UIO_USER_H */
