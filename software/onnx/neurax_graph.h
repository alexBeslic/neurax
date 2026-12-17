#ifndef NEURAX_GRAPH_H
#define NEURAX_GRAPH_H

#include "neurax_hps_ops.h"
#include "neurax_tiling.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    float *data;
    size_t *dims;
    size_t rank;
    size_t count;
    int owns_data;
} neurax_tensor_t;

typedef enum {
    NEURAX_OP_LRN,
    NEURAX_OP_GEMM,
    NEURAX_OP_SOFTMAX,
    NEURAX_OP_DROPOUT,
    NEURAX_OP_RESHAPE,
    NEURAX_OP_FPGA_CONV,
    NEURAX_OP_FPGA_RELU,
    NEURAX_OP_FPGA_MAXPOOL
} neurax_op_t;

typedef struct {
    neurax_op_t op;
    const char *name;
    size_t input[3];
    size_t input_count;
    size_t output;
    union {
        struct { size_t size; float alpha, beta, bias; } lrn;
        struct { int trans_a, trans_b; float alpha, beta; } gemm;
        struct { int64_t axis; } softmax;
        struct { const int64_t *dims; size_t rank; int allowzero; } reshape;
        struct {
            neurax_conv2d_tiling_t geometry;
            size_t tile_input_height, tile_input_width;
            size_t channel_limit, ram_word_capacity;
        } conv;
        struct {
            size_t window, stride, dilation;
            size_t pad_top, pad_left, pad_bottom, pad_right;
            int ceil_mode;
        } pool;
        const void *fpga_attributes;
    } attr;
} neurax_node_t;

typedef int (*neurax_fpga_execute_fn)(void *user,
                                      const neurax_node_t *node,
                                      const neurax_tensor_t *tensors,
                                      size_t tensor_count);

typedef struct {
    neurax_tensor_t *tensors;
    size_t tensor_count;
    const neurax_node_t *nodes;
    size_t node_count;
    int cpu_fallback;
    neurax_fpga_execute_fn fpga_execute;
    void *fpga_user;
    neurax_conv_tile_execute_fn fpga_conv_execute;
    void *fpga_conv_user;
} neurax_graph_t;

/* Tensor descriptors must be zero-initialized before first allocation. */
/* Allocates a tensor in HPS system memory (DDR-backed Linux process memory). */
int neurax_tensor_alloc(neurax_tensor_t *tensor,
                        const size_t *dims, size_t rank);
void neurax_tensor_release(neurax_tensor_t *tensor);

/* Executes nodes in order. Unsupported/missing FPGA callbacks are errors. */
int neurax_graph_run(neurax_graph_t *graph, size_t *failed_node);

#endif
