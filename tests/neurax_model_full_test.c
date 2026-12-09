#include "../software/onnx/neurax_model.h"

#include <math.h>
#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

struct mock_context {
    size_t conv_calls;
    size_t frame_height;
    size_t frame_width;
    size_t fpga_relu_calls;
    size_t fpga_pool_calls;
};

static int mock_conv(void *user, const neurax_conv_tile_t *tile,
                     const float *input, const float *weights,
                     const float *bias, float *output)
{
    struct mock_context *context = user;
    context->conv_calls++;
    context->frame_height = tile->tile_input_height;
    context->frame_width = tile->tile_input_width;
    for (size_t y = 0; y < tile->full_tile_output_height; ++y) {
        for (size_t x = 0; x < tile->full_tile_output_width; ++x) {
            for (size_t oc = 0; oc < tile->output_channel_count; ++oc) {
                double sum = bias[oc];
                for (size_t ky = 0; ky < tile->effective_kernel; ++ky) {
                    for (size_t kx = 0; kx < tile->effective_kernel; ++kx) {
                        for (size_t ic = 0; ic < tile->input_channel_count; ++ic) {
                            const size_t input_index =
                                ((y + ky) * tile->tile_input_width + x + kx) *
                                tile->input_channel_count + ic;
                            const size_t weight_index =
                                (((ky * tile->effective_kernel + kx) *
                                  tile->input_channel_count + ic) *
                                 tile->output_channel_count + oc);
                            sum += (double)input[input_index] * weights[weight_index];
                        }
                    }
                }
                output[(y * tile->full_tile_output_width + x) *
                       tile->output_channel_count + oc] = (float)sum;
            }
        }
    }
    return 0;
}

static int mock_fpga(void *user, const neurax_node_t *node,
                     const neurax_tensor_t *tensors, size_t tensor_count)
{
    struct mock_context *context = user;
    if (node->input_count != 1 || node->input[0] >= tensor_count ||
        node->output >= tensor_count)
        return -1;
    const neurax_tensor_t *input = &tensors[node->input[0]];
    const neurax_tensor_t *output = &tensors[node->output];
    if (node->op == NEURAX_OP_FPGA_RELU) {
        context->fpga_relu_calls++;
        if (input->count != output->count)
            return -1;
        for (size_t i = 0; i < input->count; ++i)
            output->data[i] = input->data[i] > 0.0f ? input->data[i] : 0.0f;
        return 0;
    }
    if (node->op == NEURAX_OP_FPGA_MAXPOOL) {
        context->fpga_pool_calls++;
        const size_t window = node->attr.pool.window;
        const size_t stride = node->attr.pool.stride;
        if (input->rank != 4 || output->rank != 4 ||
            node->attr.pool.pad_top || node->attr.pool.pad_left ||
            node->attr.pool.pad_bottom != 1 || node->attr.pool.pad_right != 1 ||
            node->attr.pool.dilation != 1 || node->attr.pool.ceil_mode)
            return -1;
        for (size_t n = 0; n < input->dims[0]; ++n) {
            for (size_t c = 0; c < input->dims[1]; ++c) {
                for (size_t oy = 0; oy < output->dims[2]; ++oy) {
                    for (size_t ox = 0; ox < output->dims[3]; ++ox) {
                        float maximum = -INFINITY;
                        for (size_t ky = 0; ky < window; ++ky) {
                            for (size_t kx = 0; kx < window; ++kx) {
                                const size_t iy = oy * stride + ky;
                                const size_t ix = ox * stride + kx;
                                if (iy >= input->dims[2] || ix >= input->dims[3])
                                    continue;
                                const size_t index =
                                    ((n * input->dims[1] + c) * input->dims[2] + iy) *
                                    input->dims[3] + ix;
                                if (input->data[index] > maximum)
                                    maximum = input->data[index];
                            }
                        }
                        const size_t out_index =
                            ((n * output->dims[1] + c) * output->dims[2] + oy) *
                            output->dims[3] + ox;
                        output->data[out_index] = maximum;
                    }
                }
            }
        }
        return 0;
    }
    return -1;
}

int main(int argc, char **argv)
{
    neurax_model_t *model = NULL;
    CHECK(argc == 2);
    CHECK(neurax_model_load(argv[1], &model) == 0);
    neurax_graph_t *graph = neurax_model_graph(model);
    struct mock_context context = {0};
    const size_t input_id = neurax_model_input_tensor(model, 0);
    const size_t output_id = neurax_model_output_tensor(model, 0);
    CHECK(input_id < graph->tensor_count && output_id < graph->tensor_count);
    for (size_t i = 0; i < graph->tensors[input_id].count; ++i)
        graph->tensors[input_id].data[i] = (float)((int)(i % 7) - 3) * 0.2f;
    graph->fpga_execute = mock_fpga;
    graph->fpga_user = &context;
    graph->fpga_conv_execute = mock_conv;
    graph->fpga_conv_user = &context;
    size_t failed_node;
    CHECK(neurax_graph_run(graph, &failed_node) == 0);
    CHECK(context.conv_calls == 1);
    CHECK(context.frame_height == 7 && context.frame_width == 9);
    CHECK(context.fpga_relu_calls == 1);
    CHECK(context.fpga_pool_calls == 1);
    float probability_sum = 0.0f;
    for (size_t i = 0; i < graph->tensors[output_id].count; ++i) {
        const float value = graph->tensors[output_id].data[i];
        CHECK(isfinite(value) && value >= 0.0f);
        probability_sum += value;
    }
    CHECK(fabsf(probability_sum - 1.0f) < 1e-5f);
    neurax_model_release(model);
    puts("Neurax full graph execution tests: PASS");
    return 0;
}
