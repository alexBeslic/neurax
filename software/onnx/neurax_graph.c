#include "neurax_graph.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checked_mul(size_t a, size_t b, size_t *out)
{
    if (!out || (a != 0 && b > SIZE_MAX / a))
        return -1;
    *out = a * b;
    return 0;
}

static int checked_add(size_t a, size_t b, size_t *out)
{
    if (!out || b > SIZE_MAX - a)
        return -1;
    *out = a + b;
    return 0;
}

static int shape_count(const size_t *dims, size_t rank, size_t *count)
{
    size_t product = 1;
    if (!dims || !count || rank == 0)
        return -1;
    for (size_t i = 0; i < rank; ++i) {
        if (dims[i] == 0 || checked_mul(product, dims[i], &product) < 0)
            return -1;
    }
    *count = product;
    return 0;
}

int neurax_tensor_alloc(neurax_tensor_t *tensor,
                        const size_t *dims, size_t rank)
{
    size_t count;
    if (!tensor || shape_count(dims, rank, &count) < 0 ||
        count > SIZE_MAX / sizeof(float) || rank > SIZE_MAX / sizeof(size_t))
        return -1;

    float *data = calloc(count, sizeof(*data));
    size_t *shape = malloc(rank * sizeof(*shape));
    if (!data || !shape) {
        free(data);
        free(shape);
        return -1;
    }
    memcpy(shape, dims, rank * sizeof(*shape));

    neurax_tensor_release(tensor);
    tensor->data = data;
    tensor->dims = shape;
    tensor->rank = rank;
    tensor->count = count;
    tensor->owns_data = 1;
    return 0;
}

void neurax_tensor_release(neurax_tensor_t *tensor)
{
    if (!tensor)
        return;
    if (tensor->owns_data)
        free(tensor->data);
    free(tensor->dims);
    memset(tensor, 0, sizeof(*tensor));
}

static int tensor_valid(const neurax_tensor_t *tensor)
{
    size_t count;
    return tensor && tensor->data && tensor->dims && tensor->rank != 0 &&
           shape_count(tensor->dims, tensor->rank, &count) == 0 &&
           count == tensor->count;
}

static int run_lrn(neurax_graph_t *graph, const neurax_node_t *node)
{
    if (node->input_count != 1)
        return -1;
    const neurax_tensor_t *in = &graph->tensors[node->input[0]];
    neurax_tensor_t *out = &graph->tensors[node->output];
    if (!tensor_valid(in) || !tensor_valid(out) || in->rank != 4 ||
        in->count != out->count)
        return -1;
    for (size_t i = 0; i < in->rank; ++i)
        if (in->dims[i] != out->dims[i])
            return -1;
    return neurax_hps_lrn_nchw(in->data, out->data,
                               in->dims[0], in->dims[1], in->dims[2], in->dims[3],
                               node->attr.lrn.size, node->attr.lrn.alpha,
                               node->attr.lrn.beta, node->attr.lrn.bias);
}

static int run_gemm(neurax_graph_t *graph, const neurax_node_t *node)
{
    if (node->input_count < 2 || node->input_count > 3)
        return -1;
    const neurax_tensor_t *a = &graph->tensors[node->input[0]];
    const neurax_tensor_t *b = &graph->tensors[node->input[1]];
    const neurax_tensor_t *c = node->input_count == 3
                              ? &graph->tensors[node->input[2]] : NULL;
    neurax_tensor_t *y = &graph->tensors[node->output];
    if (!tensor_valid(a) || !tensor_valid(b) || !tensor_valid(y) ||
        a->rank != 2 || b->rank != 2 || y->rank != 2)
        return -1;

    const size_t m = node->attr.gemm.trans_a ? a->dims[1] : a->dims[0];
    const size_t k = node->attr.gemm.trans_a ? a->dims[0] : a->dims[1];
    const size_t b_k = node->attr.gemm.trans_b ? b->dims[1] : b->dims[0];
    const size_t n = node->attr.gemm.trans_b ? b->dims[0] : b->dims[1];
    if (k != b_k || y->dims[0] != m || y->dims[1] != n)
        return -1;

    size_t c_count = 0;
    if (c) {
        if (!tensor_valid(c))
            return -1;
        c_count = c->count;
    }
    return neurax_hps_gemm(a->data, b->data, c ? c->data : NULL, y->data,
                           m, n, k, node->attr.gemm.trans_a,
                           node->attr.gemm.trans_b, node->attr.gemm.alpha,
                           node->attr.gemm.beta, c_count);
}

static int run_softmax(neurax_graph_t *graph, const neurax_node_t *node)
{
    if (node->input_count != 1)
        return -1;
    const neurax_tensor_t *in = &graph->tensors[node->input[0]];
    neurax_tensor_t *out = &graph->tensors[node->output];
    if (!tensor_valid(in) || !tensor_valid(out) || in->count != out->count ||
        in->rank != out->rank)
        return -1;
    for (size_t i = 0; i < in->rank; ++i)
        if (in->dims[i] != out->dims[i])
            return -1;

    int64_t axis = node->attr.softmax.axis;
    if (axis < 0)
        axis += (int64_t)in->rank;
    if (axis < 0 || (uint64_t)axis >= in->rank)
        return -1;

    size_t outer = 1, inner = 1;
    for (size_t i = 0; i < (size_t)axis; ++i)
        if (checked_mul(outer, in->dims[i], &outer) < 0)
            return -1;
    for (size_t i = (size_t)axis + 1; i < in->rank; ++i)
        if (checked_mul(inner, in->dims[i], &inner) < 0)
            return -1;
    return neurax_hps_softmax(in->data, out->data,
                              outer, in->dims[axis], inner);
}

static int run_reshape(neurax_graph_t *graph, const neurax_node_t *node)
{
    if (node->input_count != 1 || !node->attr.reshape.dims ||
        node->attr.reshape.rank == 0)
        return -1;
    const size_t input_id = node->input[0];
    const neurax_tensor_t *in = &graph->tensors[input_id];
    neurax_tensor_t *out = &graph->tensors[node->output];
    if (!tensor_valid(in))
        return -1;

    size_t *new_dims = malloc(node->attr.reshape.rank * sizeof(*new_dims));
    size_t count;
    if (!new_dims)
        return -1;
    if (neurax_hps_reshape_dims(in->dims, in->rank,
                                node->attr.reshape.dims,
                                node->attr.reshape.rank,
                                node->attr.reshape.allowzero,
                                new_dims, &count) < 0) {
        free(new_dims);
        return -1;
    }

    float *reshaped_data = in->data;
    const int reshaped_owns_data = input_id == node->output && in->owns_data;
    if (out->owns_data && input_id != node->output)
        free(out->data);
    free(out->dims);
    out->data = reshaped_data;
    out->dims = new_dims;
    out->rank = node->attr.reshape.rank;
    out->count = count;
    out->owns_data = reshaped_owns_data;
    return 0;
}

static int conv_output_dim(size_t input, size_t pad_before, size_t pad_after,
                           size_t kernel, size_t dilation, size_t stride,
                           size_t *output)
{
    size_t effective, padded;
    if (!output || !input || !kernel || !dilation || !stride ||
        checked_mul(kernel - 1, dilation, &effective) < 0 ||
        checked_add(effective, 1, &effective) < 0 ||
        checked_add(input, pad_before, &padded) < 0 ||
        checked_add(padded, pad_after, &padded) < 0 || padded < effective)
        return -1;
    *output = (padded - effective) / stride + 1;
    return 0;
}

static int run_conv(neurax_graph_t *graph, const neurax_node_t *node)
{
    if (node->input_count != 2 && node->input_count != 3)
        return -1;

    const neurax_tensor_t *input = &graph->tensors[node->input[0]];
    const neurax_tensor_t *weights = &graph->tensors[node->input[1]];
    const neurax_tensor_t *bias = node->input_count == 3
                                ? &graph->tensors[node->input[2]] : NULL;
    neurax_tensor_t *output = &graph->tensors[node->output];
    const neurax_conv2d_tiling_t *geometry = &node->attr.conv.geometry;
    size_t expected_h, expected_w;

    if (!tensor_valid(input) || !tensor_valid(weights) ||
        !tensor_valid(output) || input->rank != 4 || weights->rank != 4 ||
        output->rank != 4 ||
        conv_output_dim(input->dims[2], geometry->pad_top,
                        geometry->pad_bottom, geometry->kernel_height,
                        geometry->dilation_height, geometry->stride_height,
                        &expected_h) < 0 ||
        conv_output_dim(input->dims[3], geometry->pad_left,
                        geometry->pad_right, geometry->kernel_width,
                        geometry->dilation_width, geometry->stride_width,
                        &expected_w) < 0 ||
        geometry->groups == 0 ||
        input->dims[1] % geometry->groups != 0 ||
        weights->dims[0] % geometry->groups != 0 ||
        weights->dims[1] != input->dims[1] / geometry->groups ||
        weights->dims[2] != geometry->kernel_height ||
        weights->dims[3] != geometry->kernel_width ||
        output->dims[0] != input->dims[0] ||
        output->dims[1] != weights->dims[0] ||
        output->dims[2] != expected_h || output->dims[3] != expected_w)
        return -1;

    if (bias && (!tensor_valid(bias) || bias->rank != 1 ||
                 bias->dims[0] != weights->dims[0]))
        return -1;

    if (!graph->fpga_conv_execute) {
        if (!graph->cpu_fallback)
            return -1;
        for (size_t n = 0; n < input->dims[0]; ++n) {
            for (size_t oc = 0; oc < weights->dims[0]; ++oc) {
                size_t group = oc / (weights->dims[0] / geometry->groups);
                size_t input_channels = input->dims[1] / geometry->groups;
                for (size_t oy = 0; oy < output->dims[2]; ++oy) {
                    for (size_t ox = 0; ox < output->dims[3]; ++ox) {
                        double sum = bias ? bias->data[oc] : 0.0;
                        for (size_t ic = 0; ic < input_channels; ++ic) {
                            size_t input_channel = group * input_channels + ic;
                            for (size_t ky = 0; ky < geometry->kernel_height; ++ky) {
                                size_t iy_base = oy * geometry->stride_height +
                                                 ky * geometry->dilation_height;
                                if (iy_base < geometry->pad_top)
                                    continue;
                                size_t iy = iy_base - geometry->pad_top;
                                if (iy >= input->dims[2])
                                    continue;
                                for (size_t kx = 0; kx < geometry->kernel_width; ++kx) {
                                    size_t ix_base = ox * geometry->stride_width +
                                                     kx * geometry->dilation_width;
                                    if (ix_base < geometry->pad_left)
                                        continue;
                                    size_t ix = ix_base - geometry->pad_left;
                                    if (ix >= input->dims[3])
                                        continue;
                                    size_t input_index =
                                        ((n * input->dims[1] + input_channel) *
                                         input->dims[2] + iy) * input->dims[3] + ix;
                                    size_t weight_index =
                                        ((oc * weights->dims[1] + ic) *
                                         weights->dims[2] + ky) * weights->dims[3] + kx;
                                    sum += (double)input->data[input_index] *
                                           weights->data[weight_index];
                                }
                            }
                        }
                        size_t output_index =
                            ((n * output->dims[1] + oc) *
                             output->dims[2] + oy) * output->dims[3] + ox;
                        output->data[output_index] = (float)sum;
                    }
                }
            }
        }
        return 0;
    }

    neurax_conv2d_tiling_t actual_geometry = *geometry;
    actual_geometry.input_height = input->dims[2];
    actual_geometry.input_width = input->dims[3];
    size_t tile_height = node->attr.conv.tile_input_height;
    size_t tile_width = node->attr.conv.tile_input_width;
    size_t padded_tile_height, padded_tile_width;
    if (checked_add(input->dims[2], geometry->pad_top, &padded_tile_height) < 0 ||
        checked_add(padded_tile_height, geometry->pad_bottom,
                    &padded_tile_height) < 0 ||
        checked_add(input->dims[3], geometry->pad_left, &padded_tile_width) < 0 ||
        checked_add(padded_tile_width, geometry->pad_right,
                    &padded_tile_width) < 0)
        return -1;
    if (tile_height > padded_tile_height)
        tile_height = padded_tile_height;
    if (tile_width > padded_tile_width)
        tile_width = padded_tile_width;
    size_t actual_h, actual_w;
    return neurax_conv2d_tiled_f32(
        input->data, input->dims[0], input->dims[1], input->dims[2],
        input->dims[3], weights->data, weights->dims[0],
        bias ? bias->data : NULL, output->data, &actual_geometry,
        tile_height,
        tile_width,
        node->attr.conv.channel_limit,
        node->attr.conv.ram_word_capacity,
        graph->fpga_conv_execute, graph->fpga_conv_user,
        &actual_h, &actual_w) == 0 &&
        actual_h == expected_h && actual_w == expected_w ? 0 : -1;
}

/**
 * Dispatch one validated node. FPGA callbacks take priority; CPU evaluation
 * for the FPGA-tagged ReLU/MaxPool nodes is allowed only when explicitly enabled.
 */
static int run_node(neurax_graph_t *graph, const neurax_node_t *node)
{
    switch (node->op) {
    case NEURAX_OP_LRN:
        return run_lrn(graph, node);
    case NEURAX_OP_GEMM:
        return run_gemm(graph, node);
    case NEURAX_OP_SOFTMAX:
        return run_softmax(graph, node);
    case NEURAX_OP_DROPOUT: {
        if (node->input_count != 1)
            return -1;
        const neurax_tensor_t *in = &graph->tensors[node->input[0]];
        neurax_tensor_t *out = &graph->tensors[node->output];
        if (!tensor_valid(in) || !tensor_valid(out) || in->count != out->count)
            return -1;
        return neurax_hps_dropout_identity(in->data, out->data, in->count);
    }
    case NEURAX_OP_RESHAPE:
        return run_reshape(graph, node);
    case NEURAX_OP_FPGA_CONV:
        return run_conv(graph, node);
    case NEURAX_OP_FPGA_RELU: {
        if (graph->fpga_execute)
            return graph->fpga_execute(graph->fpga_user, node,
                                       graph->tensors, graph->tensor_count);
        if (!graph->cpu_fallback || node->input_count != 1 ||
            node->input[0] >= graph->tensor_count ||
            node->output >= graph->tensor_count)
            return -1;
        const neurax_tensor_t *in = &graph->tensors[node->input[0]];
        neurax_tensor_t *out = &graph->tensors[node->output];
        if (!tensor_valid(in) || !tensor_valid(out) || in->count != out->count)
            return -1;
        for (size_t i = 0; i < in->count; ++i)
            out->data[i] = in->data[i] > 0.0f ? in->data[i] : 0.0f;
        return 0;
    }
    case NEURAX_OP_FPGA_MAXPOOL: {
        if (graph->fpga_execute)
            return graph->fpga_execute(graph->fpga_user, node,
                                       graph->tensors, graph->tensor_count);
        if (!graph->cpu_fallback || node->input_count != 1)
            return -1;
        const neurax_tensor_t *in = &graph->tensors[node->input[0]];
        neurax_tensor_t *out = &graph->tensors[node->output];
        const size_t window = node->attr.pool.window;
        const size_t stride = node->attr.pool.stride;
        if (!tensor_valid(in) || !tensor_valid(out) || in->rank != 4 ||
            out->rank != 4 || window == 0 || stride == 0 ||
            node->attr.pool.dilation != 1 || node->attr.pool.ceil_mode)
            return -1;
        for (size_t n = 0; n < out->dims[0]; ++n) {
            for (size_t c = 0; c < out->dims[1]; ++c) {
                for (size_t oy = 0; oy < out->dims[2]; ++oy) {
                    for (size_t ox = 0; ox < out->dims[3]; ++ox) {
                        float maximum = -INFINITY;
                        for (size_t ky = 0; ky < window; ++ky) {
                            size_t iy_base = oy * stride + ky;
                            if (iy_base < node->attr.pool.pad_top)
                                continue;
                            size_t iy = iy_base - node->attr.pool.pad_top;
                            if (iy >= in->dims[2])
                                continue;
                            for (size_t kx = 0; kx < window; ++kx) {
                                size_t ix_base = ox * stride + kx;
                                if (ix_base < node->attr.pool.pad_left)
                                    continue;
                                size_t ix = ix_base - node->attr.pool.pad_left;
                                if (ix >= in->dims[3])
                                    continue;
                                size_t index =
                                    ((n * in->dims[1] + c) * in->dims[2] + iy) *
                                    in->dims[3] + ix;
                                if (in->data[index] > maximum)
                                    maximum = in->data[index];
                            }
                        }
                        size_t out_index =
                            ((n * out->dims[1] + c) * out->dims[2] + oy) *
                            out->dims[3] + ox;
                        out->data[out_index] = maximum;
                    }
                }
            }
        }
        return 0;
    }
    default:
        return -1;
    }
}

static void trace_tensor_range(size_t node_index, const neurax_node_t *node,
                               const neurax_tensor_t *tensor)
{
    float minimum = INFINITY;
    float maximum = -INFINITY;
    size_t nonfinite = 0;
    for (size_t i = 0; i < tensor->count; ++i) {
        const float value = tensor->data[i];
        if (!isfinite(value)) {
            ++nonfinite;
            continue;
        }
        if (value < minimum)
            minimum = value;
        if (value > maximum)
            maximum = value;
    }
    fprintf(stderr,
            "[tensor trace] node=%zu name=%s op=%d output=%zu count=%zu "
            "range=[%.9g, %.9g] nonfinite=%zu\n",
            node_index, node->name ? node->name : "", (int)node->op,
            node->output, tensor->count, minimum, maximum, nonfinite);
}

static void dump_tensor(size_t node_index, const neurax_tensor_t *tensor,
                        const char *directory)
{
    char path[1024];
    const int path_length = snprintf(path, sizeof(path), "%s/node_%02zu.f32",
                                     directory, node_index);
    if (path_length < 0 || (size_t)path_length >= sizeof(path)) {
        fprintf(stderr, "[tensor dump] path too long for node %zu\n", node_index);
        return;
    }

    FILE *file = fopen(path, "wb");
    if (!file) {
        fprintf(stderr, "[tensor dump] cannot open %s\n", path);
        return;
    }
    const size_t written = fwrite(tensor->data, sizeof(*tensor->data),
                                  tensor->count, file);
    const int close_error = fclose(file);
    if (written != tensor->count || close_error != 0)
        fprintf(stderr, "[tensor dump] incomplete write to %s\n", path);
}

/**
 * Execute the graph in topological order, validating tensor indices before each
 * dispatch. Optional environment switches report output ranges or dump raw
 * float tensors for comparing intermediate ONNX results.
 */
int neurax_graph_run(neurax_graph_t *graph, size_t *failed_node)
{
    const int trace_tensors = getenv("NEURAX_TRACE_TENSORS") != NULL;
    const char *dump_directory = getenv("NEURAX_DUMP_TENSORS_DIR");
    if (failed_node)
        *failed_node = SIZE_MAX;
    if (!graph || (graph->tensor_count && !graph->tensors) ||
        (graph->node_count && !graph->nodes))
        return -1;

    for (size_t i = 0; i < graph->node_count; ++i) {
        const neurax_node_t *node = &graph->nodes[i];
        if (node->output >= graph->tensor_count ||
            node->input_count > 3 ||
            !tensor_valid(&graph->tensors[node->output])) {
            if (failed_node)
                *failed_node = i;
            return -1;
        }
        for (size_t j = 0; j < node->input_count; ++j) {
            if (node->input[j] >= graph->tensor_count ||
                !tensor_valid(&graph->tensors[node->input[j]])) {
                if (failed_node)
                    *failed_node = i;
                return -1;
            }
        }
        if (run_node(graph, node) < 0) {
            if (failed_node)
                *failed_node = i;
            return -1;
        }
        if (trace_tensors)
            trace_tensor_range(i, node, &graph->tensors[node->output]);
        if (dump_directory && dump_directory[0] != '\0')
            dump_tensor(i, &graph->tensors[node->output], dump_directory);
    }
    return 0;
}
