#ifndef NEURAX_UIO_BACKEND_H
#define NEURAX_UIO_BACKEND_H

#include "neurax_tiling.h"
#include "neurax_graph.h"

/*
 * Opens the existing neurax-msgdma UIO device and maps coherent staging
 * buffers. The optional byte-swap flag matches the current board-test data
 * convention and should only be disabled after verifying the programmed RBF.
 */
void *neurax_uio_backend_open(int byte_swap_words);
void neurax_uio_backend_close(void *backend);

/* Callback suitable for neurax_graph_t.fpga_conv_execute. */
int neurax_uio_backend_conv_tile(void *backend,
                                 const neurax_conv_tile_t *tile,
                                 const float *input_nhwc,
                                 const float *weights_hwio,
                                 const float *bias,
                                 float *output_nhwc);

/* Handles graph ReLU and valid MaxPool nodes; other ops fail explicitly. */
int neurax_uio_backend_execute(void *backend,
                                                             const neurax_node_t *node,
                                                             const neurax_tensor_t *tensors,
                                                             size_t tensor_count);

#endif
