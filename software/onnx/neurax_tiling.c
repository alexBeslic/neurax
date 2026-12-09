#include "neurax_tiling.h"

#include <stdlib.h>
#include <string.h>

static int checked_mul(size_t a, size_t b, size_t *result)
{
    if (!result || (a != 0 && b > SIZE_MAX / a))
        return -1;
    *result = a * b;
    return 0;
}

static int checked_add(size_t a, size_t b, size_t *result)
{
    if (!result || b > SIZE_MAX - a)
        return -1;
    *result = a + b;
    return 0;
}

static int checked_product4(size_t a, size_t b, size_t c, size_t d,
                            size_t *result)
{
    size_t value;
    return checked_mul(a, b, &value) < 0 ||
           checked_mul(value, c, &value) < 0 ||
           checked_mul(value, d, result) < 0 ? -1 : 0;
}

static size_t ceil_div(size_t value, size_t divisor)
{
    return value / divisor + (value % divisor != 0);
}

static int effective_kernel(size_t kernel, size_t dilation, size_t *effective)
{
    size_t taps;
    if (!kernel || !dilation || !effective ||
        checked_mul(kernel - 1, dilation, &taps) < 0 ||
        checked_add(taps, 1, effective) < 0)
        return -1;
    return 0;
}

static int layout_fits(size_t tile_h, size_t tile_w, size_t kernel,
                       size_t stride, size_t input_channels,
                       size_t output_channels, size_t ram_words,
                       size_t *tile_out_h, size_t *tile_out_w)
{
    size_t input_words, weight_words, bias_words, output_words;
    size_t total;

    if (tile_h < kernel || tile_w < kernel || stride == 0)
        return 0;
    *tile_out_h = (tile_h - kernel) / stride + 1;
    *tile_out_w = (tile_w - kernel) / stride + 1;
    if (checked_product4(tile_h, tile_w, input_channels, 1,
                         &input_words) < 0 ||
        checked_product4(kernel, kernel, input_channels, output_channels,
                         &weight_words) < 0 ||
        checked_mul(*tile_out_h, *tile_out_w, &output_words) < 0 ||
        checked_mul(output_words, output_channels, &output_words) < 0)
        return 0;
    bias_words = output_channels;
    if (checked_add(input_words, weight_words, &total) < 0 ||
        checked_add(total, bias_words, &total) < 0 ||
        checked_add(total, output_words, &total) < 0)
        return 0;
    return total <= ram_words;
}

static int select_channel_tiles(size_t input_channels_per_group,
                                size_t output_channels_per_group,
                                size_t tile_h, size_t tile_w,
                                size_t kernel, size_t stride,
                                size_t channel_limit, size_t ram_words,
                                size_t *input_tile_channels,
                                size_t *output_tile_channels,
                                size_t *tile_out_h, size_t *tile_out_w)
{
    size_t best_calls = SIZE_MAX;
    size_t best_area = 0;
    size_t best_in = 0, best_out = 0;
    size_t best_out_h = 0, best_out_w = 0;

    for (size_t in_count = 1;
         in_count <= input_channels_per_group && in_count <= channel_limit;
         ++in_count) {
        for (size_t out_count = 1;
             out_count <= output_channels_per_group && out_count <= channel_limit;
             ++out_count) {
            size_t out_h, out_w;
            if (!layout_fits(tile_h, tile_w, kernel, stride, in_count,
                             out_count, ram_words, &out_h, &out_w))
                continue;
            size_t calls = ceil_div(input_channels_per_group, in_count);
            size_t out_calls = ceil_div(output_channels_per_group, out_count);
            if (checked_mul(calls, out_calls, &calls) < 0)
                continue;
            size_t area;
            if (checked_mul(in_count, out_count, &area) < 0)
                continue;
            if (calls < best_calls ||
                (calls == best_calls && area > best_area) ||
                (calls == best_calls && area == best_area &&
                 out_count > best_out)) {
                best_calls = calls;
                best_area = area;
                best_in = in_count;
                best_out = out_count;
                best_out_h = out_h;
                best_out_w = out_w;
            }
        }
    }

    if (!best_in || !best_out)
        return -1;
    *input_tile_channels = best_in;
    *output_tile_channels = best_out;
    *tile_out_h = best_out_h;
    *tile_out_w = best_out_w;
    return 0;
}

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
    size_t *output_width)
{
    size_t effective_h, effective_w, padded_h, padded_w;
    size_t output_h, output_w, input_per_group, output_per_group;
    size_t ci_tile, co_tile, full_out_h, full_out_w;
    size_t input_count, weight_count, output_count;
    size_t tile_input_count, tile_weight_count, tile_bias_count, tile_output_count;
    float *tile_input = NULL, *tile_weights = NULL, *tile_bias = NULL;
    float *tile_output = NULL;
    size_t hardware_channels;
    int result = -1;

    if (!input_nchw || !weights_oihw || !output_nchw || !config ||
        !execute_tile || !output_height || !output_width ||
        batch == 0 || input_channels == 0 || output_channels == 0 ||
        input_height == 0 || input_width == 0 || config->groups == 0 ||
        config->input_height != input_height ||
        config->input_width != input_width ||
        input_channels % config->groups != 0 ||
        output_channels % config->groups != 0 ||
        config->kernel_height == 0 || config->kernel_width == 0 ||
        config->stride_height == 0 || config->stride_width == 0 ||
        config->dilation_height == 0 || config->dilation_width == 0 ||
        config->stride_height != config->stride_width ||
        tile_input_height == 0 || tile_input_width == 0 ||
        channel_limit == 0 || ram_word_capacity == 0 ||
        ram_word_capacity > NEURAX_FPGA_RAM_WORD_CAPACITY ||
        config->kernel_height != config->kernel_width ||
        tile_input_height > 128 || tile_input_width > 128 ||
        input_height > (size_t)INT64_MAX || input_width > (size_t)INT64_MAX ||
        config->pad_top > (size_t)INT64_MAX ||
        config->pad_left > (size_t)INT64_MAX)
        return -1;

    if (effective_kernel(config->kernel_height, config->dilation_height,
                         &effective_h) < 0 ||
        effective_kernel(config->kernel_width, config->dilation_width,
                         &effective_w) < 0 ||
        effective_h != effective_w || effective_h > 11 ||
        effective_h > tile_input_height || effective_w > tile_input_width ||
        checked_add(input_height, config->pad_top, &padded_h) < 0 ||
        checked_add(padded_h, config->pad_bottom, &padded_h) < 0 ||
        checked_add(input_width, config->pad_left, &padded_w) < 0 ||
        checked_add(padded_w, config->pad_right, &padded_w) < 0 ||
        padded_h > (size_t)INT64_MAX || padded_w > (size_t)INT64_MAX ||
        padded_h < effective_h || padded_w < effective_w)
        return -1;

    output_h = (padded_h - effective_h) / config->stride_height + 1;
    output_w = (padded_w - effective_w) / config->stride_width + 1;
    input_per_group = input_channels / config->groups;
    output_per_group = output_channels / config->groups;
    hardware_channels = channel_limit;
    if (hardware_channels > NEURAX_FPGA_TILE_CHANNEL_LIMIT)
        hardware_channels = NEURAX_FPGA_TILE_CHANNEL_LIMIT;

    if (select_channel_tiles(input_per_group, output_per_group,
                             tile_input_height, tile_input_width, effective_h,
                             config->stride_height, hardware_channels,
                             ram_word_capacity, &ci_tile, &co_tile,
                             &full_out_h, &full_out_w) < 0)
        return -1;

    if (checked_product4(batch, input_channels, input_height, input_width,
                         &input_count) < 0 ||
        checked_product4(output_channels, input_per_group,
                         config->kernel_height, config->kernel_width,
                         &weight_count) < 0 ||
        checked_product4(batch, output_channels, output_h, output_w,
                         &output_count) < 0 ||
        input_count > SIZE_MAX / sizeof(float) ||
        weight_count > SIZE_MAX / sizeof(float) ||
        output_count > SIZE_MAX / sizeof(float) ||
        checked_product4(tile_input_height, tile_input_width, ci_tile, 1,
                         &tile_input_count) < 0 ||
        checked_product4(effective_h, effective_h, ci_tile, co_tile,
                         &tile_weight_count) < 0 ||
        checked_mul(full_out_h, full_out_w, &tile_output_count) < 0 ||
        checked_mul(tile_output_count, co_tile, &tile_output_count) < 0)
        return -1;
    tile_bias_count = co_tile;
    if (tile_input_count > SIZE_MAX / sizeof(float) ||
        tile_weight_count > SIZE_MAX / sizeof(float) ||
        tile_output_count > SIZE_MAX / sizeof(float))
        return -1;

    tile_input = malloc(tile_input_count * sizeof(*tile_input));
    tile_weights = malloc(tile_weight_count * sizeof(*tile_weights));
    tile_bias = malloc(tile_bias_count * sizeof(*tile_bias));
    tile_output = malloc(tile_output_count * sizeof(*tile_output));
    if (!tile_input || !tile_weights || !tile_bias || !tile_output)
        goto cleanup;
    memset(output_nchw, 0, output_count * sizeof(*output_nchw));

    const size_t max_tile_out_h = full_out_h;
    const size_t max_tile_out_w = full_out_w;
    const size_t in_channels_per_group = input_per_group;
    const size_t out_channels_per_group = output_per_group;

    for (size_t n = 0; n < batch; ++n) {
        for (size_t group = 0; group < config->groups; ++group) {
            for (size_t out_y = 0; out_y < output_h;
                 out_y += max_tile_out_h) {
                const size_t active_h = output_h - out_y < max_tile_out_h
                                      ? output_h - out_y : max_tile_out_h;
                for (size_t out_x = 0; out_x < output_w;
                     out_x += max_tile_out_w) {
                    const size_t active_w = output_w - out_x < max_tile_out_w
                                          ? output_w - out_x : max_tile_out_w;
                    for (size_t out_start = 0;
                         out_start < out_channels_per_group;
                         out_start += co_tile) {
                        size_t out_count = out_channels_per_group - out_start;
                        if (out_count > co_tile)
                            out_count = co_tile;
                        for (size_t in_start = 0;
                             in_start < in_channels_per_group;
                             in_start += ci_tile) {
                            size_t in_count = in_channels_per_group - in_start;
                            if (in_count > ci_tile)
                                in_count = ci_tile;
                            const int is_final_input_tile =
                                in_start + in_count == in_channels_per_group;
                            const size_t global_in_start =
                                group * in_channels_per_group + in_start;
                            const size_t global_out_start =
                                group * out_channels_per_group + out_start;

                            memset(tile_input, 0,
                                   tile_input_count * sizeof(*tile_input));
                            memset(tile_weights, 0,
                                   tile_weight_count * sizeof(*tile_weights));
                            for (size_t oc = 0; oc < out_count; ++oc) {
                                const size_t global_oc = global_out_start + oc;
                                tile_bias[oc] = is_final_input_tile && bias
                                              ? bias[global_oc] : 0.0f;
                            }

                            const int64_t base_y =
                                (int64_t)(out_y * config->stride_height) -
                                (int64_t)config->pad_top;
                            const int64_t base_x =
                                (int64_t)(out_x * config->stride_width) -
                                (int64_t)config->pad_left;
                            for (size_t ty = 0; ty < tile_input_height; ++ty) {
                                const int64_t source_y = base_y + (int64_t)ty;
                                if (source_y < 0 ||
                                    (uint64_t)source_y >= input_height)
                                    continue;
                                for (size_t tx = 0; tx < tile_input_width; ++tx) {
                                    const int64_t source_x = base_x + (int64_t)tx;
                                    if (source_x < 0 ||
                                        (uint64_t)source_x >= input_width)
                                        continue;
                                    for (size_t ic = 0; ic < in_count; ++ic) {
                                        const size_t source_index =
                                            ((n * input_channels + global_in_start + ic) *
                                             input_height + (size_t)source_y) *
                                            input_width + (size_t)source_x;
                                        const size_t tile_index =
                                            (ty * tile_input_width + tx) * in_count + ic;
                                        tile_input[tile_index] = input_nchw[source_index];
                                    }
                                }
                            }

                            for (size_t ky = 0; ky < effective_h; ++ky) {
                                if (ky % config->dilation_height != 0)
                                    continue;
                                const size_t source_ky = ky / config->dilation_height;
                                for (size_t kx = 0; kx < effective_h; ++kx) {
                                    if (kx % config->dilation_width != 0)
                                        continue;
                                    const size_t source_kx = kx / config->dilation_width;
                                    for (size_t ic = 0; ic < in_count; ++ic) {
                                        const size_t global_ic = in_start + ic;
                                        for (size_t oc = 0; oc < out_count; ++oc) {
                                            const size_t global_oc = global_out_start + oc;
                                            const size_t src_weight =
                                                ((global_oc * in_channels_per_group +
                                                  global_ic) * config->kernel_height +
                                                 source_ky) * config->kernel_width +
                                                source_kx;
                                            const size_t dst_weight =
                                                (((ky * effective_h + kx) * in_count + ic) *
                                                 out_count + oc);
                                            tile_weights[dst_weight] =
                                                weights_oihw[src_weight];
                                        }
                                    }
                                }
                            }

                            neurax_conv_tile_t tile = {
                                .tile_input_height = tile_input_height,
                                .tile_input_width = tile_input_width,
                                .tile_output_height = active_h,
                                .tile_output_width = active_w,
                                .full_tile_output_height = full_out_h,
                                .full_tile_output_width = full_out_w,
                                .effective_kernel = effective_h,
                                .stride = config->stride_height,
                                .batch_index = n,
                                .group_index = group,
                                .output_y = out_y,
                                .output_x = out_x,
                                .input_channel_start = global_in_start,
                                .input_channel_count = in_count,
                                .output_channel_start = global_out_start,
                                .output_channel_count = out_count,
                                .final_input_channel_tile = is_final_input_tile
                            };
                            memset(tile_output, 0,
                                   tile_output_count * sizeof(*tile_output));
                            if (execute_tile(execute_user, &tile, tile_input,
                                             tile_weights, tile_bias,
                                             tile_output) < 0)
                                goto cleanup;

                            for (size_t oy = 0; oy < active_h; ++oy) {
                                for (size_t ox = 0; ox < active_w; ++ox) {
                                    for (size_t oc = 0; oc < out_count; ++oc) {
                                        const size_t tile_index =
                                            (oy * full_out_w + ox) * out_count + oc;
                                        const size_t global_oc = global_out_start + oc;
                                        const size_t output_index =
                                            ((n * output_channels + global_oc) *
                                             output_h + out_y + oy) * output_w +
                                            out_x + ox;
                                        output_nchw[output_index] +=
                                            tile_output[tile_index];
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    *output_height = output_h;
    *output_width = output_w;
    result = 0;

cleanup:
    free(tile_output);
    free(tile_bias);
    free(tile_weights);
    free(tile_input);
    return result;
}
