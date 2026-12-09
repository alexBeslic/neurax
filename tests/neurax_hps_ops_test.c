#include "../software/onnx/neurax_graph.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static int near(float actual, float expected, float tolerance)
{
    return fabsf(actual - expected) <= tolerance;
}

static int mock_conv_tile(void *user, const neurax_conv_tile_t *tile,
                          const float *input, const float *weights,
                          const float *bias, float *output)
{
    (void)user;
    const size_t channels_in = tile->input_channel_count;
    const size_t channels_out = tile->output_channel_count;
    for (size_t y = 0; y < tile->full_tile_output_height; ++y) {
        for (size_t x = 0; x < tile->full_tile_output_width; ++x) {
            for (size_t oc = 0; oc < channels_out; ++oc) {
                double value = bias[oc];
                for (size_t ky = 0; ky < tile->effective_kernel; ++ky) {
                    for (size_t kx = 0; kx < tile->effective_kernel; ++kx) {
                        for (size_t ic = 0; ic < channels_in; ++ic) {
                            const size_t input_index =
                                ((y + ky) * tile->tile_input_width + x + kx) *
                                channels_in + ic;
                            const size_t weight_index =
                                (((ky * tile->effective_kernel + kx) * channels_in + ic) *
                                 channels_out + oc);
                            value += (double)input[input_index] * weights[weight_index];
                        }
                    }
                }
                output[(y * tile->full_tile_output_width + x) * channels_out + oc] =
                    (float)value;
            }
        }
    }
    return 0;
}

int main(void)
{
    {
        const float input[] = {0.0f, logf(2.0f), logf(3.0f)};
        float output[3];
        CHECK(neurax_hps_softmax(input, output, 1, 3, 1) == 0);
        CHECK(near(output[0], 1.0f / 6.0f, 1e-6f));
        CHECK(near(output[1], 2.0f / 6.0f, 1e-6f));
        CHECK(near(output[2], 3.0f / 6.0f, 1e-6f));
    }

    {
        const float a[] = {1, 2, 3, 4};
        const float b[] = {5, 6, 7, 8};
        const float bias[] = {1, 2};
        const float expected[] = {20, 24, 44, 52};
        float y[4];
        CHECK(neurax_hps_gemm(a, b, bias, y, 2, 2, 2,
                              0, 0, 1.0f, 1.0f, 2) == 0);
        for (size_t i = 0; i < 4; ++i)
            CHECK(near(y[i], expected[i], 1e-6f));
    }

    {
        const float a[] = {1, 2, 3};
        const float b_transposed[] = {1, 2, 3, 4, 5, 6};
        const float expected[] = {14, 32};
        float y[2];
        CHECK(neurax_hps_gemm(a, b_transposed, NULL, y, 1, 2, 3,
                              0, 1, 1.0f, 0.0f, 0) == 0);
        CHECK(near(y[0], expected[0], 1e-6f));
        CHECK(near(y[1], expected[1], 1e-6f));
    }

    {
        const float input[] = {2.0f, -2.0f};
        float output[2];
        const float expected = 2.0f / sqrtf(1.0f + (0.1f / 5.0f) * 4.0f);
        CHECK(neurax_hps_lrn_nchw(input, output, 1, 1, 1, 2,
                                  5, 0.1f, 0.5f, 1.0f) == 0);
        CHECK(near(output[0], expected, 1e-6f));
        CHECK(near(output[1], -expected, 1e-6f));
    }

    {
        const size_t input_dims[] = {1, 96, 54, 54};
        const int64_t spec[] = {1, -1};
        size_t output_dims[2];
        size_t count = 0;
        CHECK(neurax_hps_reshape_dims(input_dims, 4, spec, 2, 0,
                                      output_dims, &count) == 0);
        CHECK(output_dims[0] == 1 && output_dims[1] == 279936);
        CHECK(count == 279936);
    }

    {
        neurax_tensor_t tensors[5] = {{0}};
        const size_t a_dims[] = {1, 2};
        const size_t b_dims[] = {2, 2};
        const size_t bias_dims[] = {2};
        const size_t y_dims[] = {1, 2};
        CHECK(neurax_tensor_alloc(&tensors[0], a_dims, 2) == 0);
        CHECK(neurax_tensor_alloc(&tensors[1], b_dims, 2) == 0);
        CHECK(neurax_tensor_alloc(&tensors[2], bias_dims, 1) == 0);
        CHECK(neurax_tensor_alloc(&tensors[3], y_dims, 2) == 0);
        CHECK(neurax_tensor_alloc(&tensors[4], y_dims, 2) == 0);
        tensors[0].data[0] = 1.0f;
        tensors[0].data[1] = 2.0f;
        tensors[1].data[0] = 1.0f;
        tensors[1].data[1] = 2.0f;
        tensors[1].data[2] = 3.0f;
        tensors[1].data[3] = 4.0f;
        tensors[2].data[0] = 0.0f;
        tensors[2].data[1] = 0.0f;

        neurax_node_t nodes[2] = {0};
        nodes[0].op = NEURAX_OP_GEMM;
        nodes[0].name = "test-gemm";
        nodes[0].input[0] = 0;
        nodes[0].input[1] = 1;
        nodes[0].input[2] = 2;
        nodes[0].input_count = 3;
        nodes[0].output = 3;
        nodes[0].attr.gemm.alpha = 1.0f;
        nodes[0].attr.gemm.beta = 1.0f;

        nodes[1].op = NEURAX_OP_SOFTMAX;
        nodes[1].name = "test-softmax";
        nodes[1].input[0] = 3;
        nodes[1].input_count = 1;
        nodes[1].output = 4;
        nodes[1].attr.softmax.axis = 1;

        neurax_graph_t graph = {
            .tensors = tensors,
            .tensor_count = 5,
            .nodes = nodes,
            .node_count = 2
        };
        size_t failed_node;
        CHECK(neurax_graph_run(&graph, &failed_node) == 0);
        CHECK(near(tensors[4].data[0], 0.04742587f, 1e-6f));
        CHECK(near(tensors[4].data[1], 0.95257413f, 1e-6f));
        for (size_t i = 0; i < 5; ++i)
            neurax_tensor_release(&tensors[i]);
    }

    {
        const float input[] = {1.0f, 2.0f, 3.0f};
        float output[3] = {0};
        CHECK(neurax_hps_dropout_identity(input, output, 3) == 0);
        CHECK(memcmp(input, output, sizeof(input)) == 0);
    }

    {
        neurax_tensor_t tensors[3] = {{0}};
        const size_t input_dims[] = {1, 1, 4, 4};
        const size_t weight_dims[] = {1, 1, 1, 1};
        const size_t output_dims[] = {1, 1, 4, 4};
        CHECK(neurax_tensor_alloc(&tensors[0], input_dims, 4) == 0);
        CHECK(neurax_tensor_alloc(&tensors[1], weight_dims, 4) == 0);
        CHECK(neurax_tensor_alloc(&tensors[2], output_dims, 4) == 0);
        for (size_t i = 0; i < 16; ++i)
            tensors[0].data[i] = (float)i;
        tensors[1].data[0] = 2.0f;

        neurax_node_t node = {0};
        node.op = NEURAX_OP_FPGA_CONV;
        node.name = "mock-tiled-conv";
        node.input[0] = 0;
        node.input[1] = 1;
        node.input_count = 2;
        node.output = 2;
        node.attr.conv.geometry = (neurax_conv2d_tiling_t) {
            .input_height = 4, .input_width = 4,
            .kernel_height = 1, .kernel_width = 1,
            .stride_height = 1, .stride_width = 1,
            .dilation_height = 1, .dilation_width = 1,
            .groups = 1
        };
        node.attr.conv.tile_input_height = 4;
        node.attr.conv.tile_input_width = 4;
        node.attr.conv.channel_limit = 1;
        node.attr.conv.ram_word_capacity = 64;
        neurax_graph_t graph = {
            .tensors = tensors,
            .tensor_count = 3,
            .nodes = &node,
            .node_count = 1,
            .fpga_conv_execute = mock_conv_tile
        };
        size_t failed_node;
        CHECK(neurax_graph_run(&graph, &failed_node) == 0);
        for (size_t i = 0; i < 16; ++i)
            CHECK(near(tensors[2].data[i], (float)i * 2.0f, 1e-6f));
        for (size_t i = 0; i < 3; ++i)
            neurax_tensor_release(&tensors[i]);
    }

    {
        const float input[] = {1.5f, -2.0f, 0.125f};
        int32_t fixed[3];
        float output[3];
        CHECK(neurax_hps_quantize_q24_8(input, fixed, 3) == 0);
        CHECK(fixed[0] == 384 && fixed[1] == -512 && fixed[2] == 32);
        CHECK(neurax_hps_dequantize_q24_8(fixed, output, 3) == 0);
        for (size_t i = 0; i < 3; ++i)
            CHECK(near(output[i], input[i], 1e-7f));
        const float overflow[] = {1.0e10f};
        CHECK(neurax_hps_quantize_q24_8(overflow, fixed, 1) < 0);
    }

    {
        const double safe_limit = ((double)INT32_MAX / 256.0) * 0.95;
        double input_scale, weight_scale;
        CHECK(neurax_hps_select_q24_8_scales(
                  2.0, 0.25, 10.0, &input_scale, &weight_scale) == 0);
        CHECK(2.0 * input_scale <= safe_limit);
        CHECK(0.25 * weight_scale <= safe_limit);
        CHECK(10.0 * input_scale * weight_scale <= safe_limit * (1.0 + 1e-12));
        CHECK(input_scale > 1.0 && weight_scale > 1.0);
        CHECK(neurax_hps_select_q24_8_scales(
                  2.0, 0.25, 1.0e9, &input_scale, &weight_scale) == 0);
        CHECK(1.0e9 * input_scale * weight_scale <= safe_limit * (1.0 + 1e-12));
        CHECK(input_scale < 1.0 && weight_scale < 1.0);
    }

    {
        const float input[] = {9502672.0f, -9502672.0f, 0.125f};
        int32_t fixed[3];
        float output[3];
        double input_scale;
        CHECK(neurax_hps_quantize_q24_8_auto_scale(
                  input, fixed, 3, &input_scale) == 0);
        CHECK(input_scale > 0.0 && input_scale < 1.0);
        for (size_t i = 0; i < 3; ++i)
            if (fixed[i] < 0)
                fixed[i] = 0; /* model FPGA ReLU */
        CHECK(neurax_hps_dequantize_q24_8(fixed, output, 3) == 0);
        for (size_t i = 0; i < 3; ++i) {
            const float restored = (float)((double)output[i] / input_scale);
            const float expected = input[i] > 0.0f ? input[i] : 0.0f;
            CHECK(near(restored, expected, 0.01f));
        }
        const float non_finite[] = {NAN};
        CHECK(neurax_hps_quantize_q24_8_auto_scale(
                  non_finite, fixed, 1, &input_scale) < 0);
    }

    {
        const float input[] = {0.25f, -0.5f, 0.125f};
        int32_t fixed[3];
        float output[3];
        double input_scale;
        CHECK(neurax_hps_quantize_q24_8_auto_scale(
                  input, fixed, 3, &input_scale) == 0);
        CHECK(input_scale > 1.0e6);
        for (size_t i = 0; i < 3; ++i)
            if (fixed[i] < 0)
                fixed[i] = 0;
        CHECK(neurax_hps_dequantize_q24_8(fixed, output, 3) == 0);
        for (size_t i = 0; i < 3; ++i) {
            const float restored = (float)((double)output[i] / input_scale);
            const float expected = input[i] > 0.0f ? input[i] : 0.0f;
            CHECK(near(restored, expected, 1.0e-7f));
        }
    }

    puts("HPS ONNX operator tests: PASS");
    return 0;
}
