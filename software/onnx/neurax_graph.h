/**
 * @file neurax_graph.h
 * @brief In-memory tensor graph and execution interface for Neurax ONNX models.
 *
 * Model loading produces tensors and ordered nodes; this layer dispatches CPU
 * operators locally and FPGA operators through callbacks supplied by the
 * caller. FPGA register/DMA details are intentionally kept out of this API.
 */
#ifndef NEURAX_GRAPH_H
#define NEURAX_GRAPH_H

#include "neurax_hps_ops.h"
#include "neurax_tiling.h"

#include <stddef.h>
#include <stdint.h>

/** Runtime tensor descriptor. Dimensions are stored in ONNX logical order. */
typedef struct {
    /** Float32 tensor values; memory is owned only when owns_data is nonzero. */
    float *data;
    /** Array of rank dimension sizes. */
    size_t *dims;
    /** Number of entries in dims. */
    size_t rank;
    /** Product of all dimensions. */
    size_t count;
    /** Nonzero if neurax_tensor_alloc() allocated data/dims. */
    int owns_data;
} neurax_tensor_t;

/** Operator kind represented by one graph node. */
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

/** One operation and indices of its input/output tensors in neurax_graph_t. */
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

/**
 * @brief Callback for graph-level FPGA operators such as ReLU and MaxPool.
 * @return 0 when execution succeeds, nonzero on unsupported configuration/error.
 */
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

/**
 * @brief Allocate float data and shape storage for a tensor.
 *
 * The descriptor must be zero-initialized before its first allocation. The
 * resulting float buffer resides in HPS process memory, not FPGA RAM.
 * @param tensor Descriptor to initialize.
 * @param dims Shape values to copy.
 * @param rank Number of dimensions.
 * @return 0 on success, -1 on invalid dimensions or allocation failure.
 */
int neurax_tensor_alloc(neurax_tensor_t *tensor,
                        const size_t *dims, size_t rank);

/** @brief Free owned tensor storage and clear its descriptor. */
void neurax_tensor_release(neurax_tensor_t *tensor);

/**
 * @brief Execute graph nodes in order, dispatching to CPU or FPGA callbacks.
 * @param graph Graph, tensors, nodes, and execution callbacks.
 * @param failed_node Optional output for the index of the node that failed.
 * @return 0 when all nodes complete; -1 on invalid graph or operator failure.
 */
int neurax_graph_run(neurax_graph_t *graph, size_t *failed_node);

#endif
