/**
 * @file neurax_uio_backend.h
 * @brief Adapter from ONNX graph/tile callbacks to the Neurax BSP.
 *
 * Graph/tiling code supplies floating-point tensors. This backend handles
 * fixed-point quantization, RAM image construction, BSP operations, and result
 * scaling. DMA descriptor and register protocols remain in lower layers.
 */
#ifndef NEURAX_UIO_BACKEND_H
#define NEURAX_UIO_BACKEND_H

#include "neurax_tiling.h"
#include "neurax_graph.h"

/**
 * @brief Open the BSP-backed hardware execution context.
 *
 * The byte-swap flag preserves the currently observed board data convention;
 * disable it only after verifying the programmed RBF and memory byte lanes.
 * @param byte_swap_words Nonzero to reverse bytes in each 32-bit RAM word.
 * @return Opaque backend context, or NULL if UIO/BSP setup or magic-ID check fails.
 */
void *neurax_uio_backend_open(int byte_swap_words);

/** @brief Close a backend context returned by neurax_uio_backend_open(). */
void neurax_uio_backend_close(void *backend);

/**
 * @brief Execute one prepared convolution tile in hardware.
 *
 * Suitable for neurax_graph_t.fpga_conv_execute. Input, weights, bias, and
 * output use the tile callback's NHWC/HWIO data contract.
 * @return 0 on success, -1 on invalid tile, FPGA/DMA failure, or timeout.
 */
int neurax_uio_backend_conv_tile(void *backend,
                                 const neurax_conv_tile_t *tile,
                                 const float *input_nhwc,
                                 const float *weights_hwio,
                                 const float *bias,
                                 float *output_nhwc);

/**
 * @brief Execute supported graph-level FPGA operators.
 *
 * Currently handles ReLU and valid MaxPool nodes; unsupported node types or
 * graph configurations fail explicitly instead of silently using CPU math.
 * @return 0 on success, -1 for unsupported nodes, invalid tensors, or hardware error.
 */
int neurax_uio_backend_execute(void *backend,
                               const neurax_node_t *node,
                               const neurax_tensor_t *tensors,
                               size_t tensor_count);

#endif
