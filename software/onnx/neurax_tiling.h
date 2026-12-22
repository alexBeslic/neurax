/**
 * @file neurax_tiling.h
 * @brief Convert full ONNX Conv2D operations into bounded FPGA tile calls.
 *
 * The tiler owns layout conversion, padding/dilation expansion, channel
 * partitioning, and stitching tile outputs. The callback receives NHWC tile
 * buffers even though this API accepts full tensors in NCHW/OIHW order.
 */
#ifndef NEURAX_TILING_H
#define NEURAX_TILING_H

#include <stddef.h>
#include <stdint.h>

#define NEURAX_FPGA_TILE_INPUT_HEIGHT 100u
#define NEURAX_FPGA_TILE_INPUT_WIDTH  100u
#define NEURAX_FPGA_TILE_CHANNEL_LIMIT 16u
#define NEURAX_FPGA_RAM_WORD_CAPACITY 65536u

/** Conv geometry from an ONNX node, including asymmetric padding and groups. */
typedef struct {
    size_t input_height;
    size_t input_width;
    size_t kernel_height;
    size_t kernel_width;
    size_t stride_height;
    size_t stride_width;
    size_t dilation_height;
    size_t dilation_width;
    size_t pad_top;
    size_t pad_left;
    size_t pad_bottom;
    size_t pad_right;
    size_t groups;
} neurax_conv2d_tiling_t;

/** Geometry and offsets for the single tile passed to the execution callback. */
typedef struct {
    size_t tile_input_height;
    size_t tile_input_width;
    size_t tile_output_height;
    size_t tile_output_width;
    size_t full_tile_output_height;
    size_t full_tile_output_width;
    size_t effective_kernel;
    size_t stride;
    size_t batch_index;
    size_t group_index;
    size_t output_y;
    size_t output_x;
    size_t input_channel_start;
    size_t input_channel_count;
    size_t output_channel_start;
    size_t output_channel_count;
    int final_input_channel_tile;
} neurax_conv_tile_t;

/**
 * @brief Per-tile execution callback data contract.
 * - input_nhwc is tile_input_height x tile_input_width x input_channel_count.
 * - weights_hwio is effective_kernel x effective_kernel x
 *   input_channel_count x output_channel_count; dilated taps are zero-filled.
 * - bias contains output_channel_count values and is zero for non-final input
 *   channel tiles, so hardware/software must not add bias more than once.
 * - output_nhwc has full_tile_output_height x full_tile_output_width x
 *   output_channel_count elements. Only the leading tile_output_height x
 *   tile_output_width region is consumed by the tiler.
 */
typedef int (*neurax_conv_tile_execute_fn)(
    void *user,
    const neurax_conv_tile_t *tile,
    const float *input_nhwc,
    const float *weights_hwio,
    const float *bias,
    float *output_nhwc);

/*
 * @brief Execute Conv2D with bounded spatial and channel tiles.
 *
 * Full input is NCHW, weights are OIHW, and output is NCHW. A callback runs
 * one tile on FPGA (or a test mock); callback buffers are NHWC as specified
 * above. Dilation is expanded with zero-filled kernel taps, while asymmetric
 * padding is materialized into each input tile. Tile frame limits default to
 * the FPGA's supported 100x100 area.
 *
 * @param input_nchw Input tensor data.
 * @param batch Number of batches in the input.
 * @param input_channels Input feature channels.
 * @param input_height Input image height.
 * @param input_width Input image width.
 * @param weights_oihw Conv weights in output/input/channel/kernel order.
 * @param output_channels Number of output feature channels.
 * @param bias Bias vector with one value per output channel.
 * @param output_nchw Destination tensor in NCHW order.
 * @param config Kernel, stride, dilation, padding, and group geometry.
 * @param tile_input_height Maximum input tile height.
 * @param tile_input_width Maximum input tile width.
 * @param channel_limit Maximum channels passed per tile.
 * @param ram_word_capacity Available FPGA RAM capacity in 32-bit words.
 * @param execute_tile Callback that executes a single prepared tile.
 * @param execute_user Opaque pointer forwarded to execute_tile.
 * @param output_height Optional output for computed output height.
 * @param output_width Optional output for computed output width.
 * @return 0 on success, -1 for invalid geometry, capacity, or callback failure.
 */
int neurax_conv2d_tiled_f32(
    const float *input_nchw,
    size_t batch,
    size_t input_channels,
    size_t input_height,
    size_t input_width,
    const float *weights_oihw,
    size_t output_channels,
    const float *bias,
    float *output_nchw,
    const neurax_conv2d_tiling_t *config,
    size_t tile_input_height,
    size_t tile_input_width,
    size_t channel_limit,
    size_t ram_word_capacity,
    neurax_conv_tile_execute_fn execute_tile,
    void *execute_user,
    size_t *output_height,
    size_t *output_width);

#endif
