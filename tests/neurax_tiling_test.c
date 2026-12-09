#include "../software/onnx/neurax_tiling.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

struct mock_context {
    size_t calls;
    size_t saw_partial_bias;
    size_t saw_final_bias;
};

static int mock_conv(void *user, const neurax_conv_tile_t *tile,
                     const float *input, const float *weights,
                     const float *bias, float *output)
{
    struct mock_context *context = user;
    const size_t channels_in = tile->input_channel_count;
    const size_t channels_out = tile->output_channel_count;
    const size_t output_h = tile->full_tile_output_height;
    const size_t output_w = tile->full_tile_output_width;
    const size_t kernel = tile->effective_kernel;
    context->calls++;

    if (!tile->final_input_channel_tile) {
        for (size_t oc = 0; oc < channels_out; ++oc) {
            if (bias[oc] != 0.0f)
                return -1;
        }
        context->saw_partial_bias++;
    } else {
        context->saw_final_bias++;
    }

    for (size_t y = 0; y < output_h; ++y) {
        for (size_t x = 0; x < output_w; ++x) {
            for (size_t oc = 0; oc < channels_out; ++oc) {
                double sum = bias[oc];
                for (size_t ky = 0; ky < kernel; ++ky) {
                    for (size_t kx = 0; kx < kernel; ++kx) {
                        for (size_t ic = 0; ic < channels_in; ++ic) {
                            const size_t input_index =
                                ((y + ky) * tile->tile_input_width + x + kx) *
                                channels_in + ic;
                            const size_t weight_index =
                                (((ky * kernel + kx) * channels_in + ic) *
                                 channels_out + oc);
                            sum += (double)input[input_index] *
                                   (double)weights[weight_index];
                        }
                    }
                }
                output[(y * output_w + x) * channels_out + oc] = (float)sum;
            }
        }
    }
    return 0;
}

static float reference_value(const float *input, const float *weights,
                             const float *bias, size_t in_channels,
                             size_t out_channels, size_t in_h, size_t in_w,
                             size_t out_h, size_t out_w, size_t y, size_t x,
                             size_t out_channel,
                             const neurax_conv2d_tiling_t *config)
{
    const size_t in_per_group = in_channels / config->groups;
    const size_t out_per_group = out_channels / config->groups;
    const size_t group = out_channel / out_per_group;
    double sum = bias ? bias[out_channel] : 0.0;
    for (size_t icg = 0; icg < in_per_group; ++icg) {
        const size_t ic = group * in_per_group + icg;
        for (size_t ky = 0; ky < config->kernel_height; ++ky) {
            for (size_t kx = 0; kx < config->kernel_width; ++kx) {
                const int64_t iy = (int64_t)(y * config->stride_height +
                    ky * config->dilation_height) - (int64_t)config->pad_top;
                const int64_t ix = (int64_t)(x * config->stride_width +
                    kx * config->dilation_width) - (int64_t)config->pad_left;
                if (iy < 0 || ix < 0 || (uint64_t)iy >= in_h ||
                    (uint64_t)ix >= in_w)
                    continue;
                const size_t input_index =
                    (ic * in_h + (size_t)iy) * in_w + (size_t)ix;
                const size_t weight_index =
                    ((out_channel * in_per_group + icg) *
                     config->kernel_height + ky) * config->kernel_width + kx;
                sum += (double)input[input_index] * weights[weight_index];
            }
        }
    }
    (void)out_h;
    (void)out_w;
    return (float)sum;
}

int main(void)
{
    enum { BATCH = 1, CI = 4, CO = 4, H = 5, W = 6, KH = 2, KW = 2 };
    float input[BATCH * CI * H * W];
    float weights[CO * (CI / 2) * KH * KW];
    float bias[CO];
    float output[BATCH * CO * 4 * 7];
    struct mock_context context = {0};
    const neurax_conv2d_tiling_t config = {
        .input_height = H,
        .input_width = W,
        .kernel_height = KH,
        .kernel_width = KW,
        .stride_height = 1,
        .stride_width = 1,
        .dilation_height = 2,
        .dilation_width = 2,
        .pad_top = 1,
        .pad_left = 2,
        .pad_bottom = 0,
        .pad_right = 1,
        .groups = 2
    };
    size_t out_h = 0, out_w = 0;

    for (size_t i = 0; i < sizeof(input) / sizeof(input[0]); ++i)
        input[i] = (float)((int)(i % 9) - 4) * 0.25f;
    for (size_t i = 0; i < sizeof(weights) / sizeof(weights[0]); ++i)
        weights[i] = (float)((int)(i % 5) - 2) * 0.125f;
    for (size_t i = 0; i < CO; ++i)
        bias[i] = (float)((int)i - 1) * 0.0625f;

    CHECK(neurax_conv2d_tiled_f32(
        input, BATCH, CI, H, W, weights, CO, bias, output, &config,
        4, 4, 1, 64, mock_conv, &context, &out_h, &out_w) == 0);
    CHECK(out_h == 4 && out_w == 7);
    CHECK(context.calls > 4);
    CHECK(context.saw_partial_bias > 0);
    CHECK(context.saw_final_bias > 0);
    for (size_t oc = 0; oc < CO; ++oc) {
        for (size_t y = 0; y < out_h; ++y) {
            for (size_t x = 0; x < out_w; ++x) {
                const size_t index = (oc * out_h + y) * out_w + x;
                const float expected = reference_value(
                    input, weights, bias, CI, CO, H, W, out_h, out_w,
                    y, x, oc, &config);
                if (fabsf(output[index] - expected) > 1e-5f) {
                    fprintf(stderr,
                            "mismatch at c=%zu y=%zu x=%zu: got %.8f expected %.8f\n",
                            oc, y, x, output[index], expected);
                    return 1;
                }
            }
        }
    }

    CHECK(neurax_conv2d_tiled_f32(
        input, BATCH, CI, H, W, weights, CO, bias, output, &config,
        4, 4, 1, 16, mock_conv, &context, &out_h, &out_w) < 0);
    puts("Neurax tiled Conv tests: PASS");
    return 0;
}
