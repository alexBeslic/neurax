#include "neurax_model.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NXB_MAX_TENSORS 100000u
#define NXB_MAX_NODES   100000u
#define NXB_MAX_RANK    8u
#define NXB_MAX_IO      1024u
#define NXB_INITIALIZER 1u

struct neurax_model {
    neurax_graph_t graph;
    neurax_tensor_t *tensors;
    neurax_node_t *nodes;
    int64_t **reshape_dims;
    size_t *inputs;
    size_t *outputs;
    size_t input_count;
    size_t output_count;
};

static int read_bytes(FILE *file, void *data, size_t size)
{
    return size == 0 || fread(data, 1, size, file) == size ? 0 : -1;
}

static int read_u8(FILE *file, uint8_t *value)
{
    return read_bytes(file, value, sizeof(*value));
}

static int read_u16(FILE *file, uint16_t *value)
{
    uint8_t bytes[2];
    if (read_bytes(file, bytes, sizeof(bytes)) < 0)
        return -1;
    *value = (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
    return 0;
}

static int read_u32(FILE *file, uint32_t *value)
{
    uint8_t bytes[4];
    if (read_bytes(file, bytes, sizeof(bytes)) < 0)
        return -1;
    *value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
             ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
    return 0;
}

static int read_u64(FILE *file, uint64_t *value)
{
    uint8_t bytes[8];
    if (read_bytes(file, bytes, sizeof(bytes)) < 0)
        return -1;
    *value = (uint64_t)bytes[0] | ((uint64_t)bytes[1] << 8) |
             ((uint64_t)bytes[2] << 16) | ((uint64_t)bytes[3] << 24) |
             ((uint64_t)bytes[4] << 32) | ((uint64_t)bytes[5] << 40) |
             ((uint64_t)bytes[6] << 48) | ((uint64_t)bytes[7] << 56);
    return 0;
}

static int read_i64(FILE *file, int64_t *value)
{
    uint64_t bits;
    if (read_u64(file, &bits) < 0)
        return -1;
    memcpy(value, &bits, sizeof(bits));
    return 0;
}

static int read_f32(FILE *file, float *value)
{
    uint32_t bits;
    if (read_u32(file, &bits) < 0)
        return -1;
    memcpy(value, &bits, sizeof(bits));
    return 0;
}

static int read_f32_array(FILE *file, float *values, size_t count)
{
    if (count > SIZE_MAX / sizeof(*values))
        return -1;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return read_bytes(file, values, count * sizeof(*values));
#else
    for (size_t i = 0; i < count; ++i)
        if (read_f32(file, &values[i]) < 0)
            return -1;
    return 0;
#endif
}

static int read_u32_size(FILE *file, size_t *value)
{
    uint32_t temp;
    if (read_u32(file, &temp) < 0)
        return -1;
    *value = temp;
    return 0;
}

static int checked_tensor_count(const size_t *dims, size_t rank, size_t *count)
{
    size_t product = 1;
    if (!dims || !count || rank == 0 || rank > NXB_MAX_RANK)
        return -1;
    for (size_t i = 0; i < rank; ++i) {
        if (dims[i] == 0 || product > SIZE_MAX / dims[i])
            return -1;
        product *= dims[i];
    }
    *count = product;
    return 0;
}

static int read_tensor(FILE *file, neurax_tensor_t *tensor)
{
    uint8_t rank, flags;
    uint16_t reserved;
    uint64_t disk_count;
    size_t dims[NXB_MAX_RANK];
    size_t count;

    if (read_u8(file, &rank) < 0 || read_u8(file, &flags) < 0 ||
        read_u16(file, &reserved) < 0 || read_u64(file, &disk_count) < 0 ||
        rank == 0 || rank > NXB_MAX_RANK ||
        (flags & ~NXB_INITIALIZER) != 0 || reserved != 0)
        return -1;
    for (size_t i = 0; i < rank; ++i) {
        uint64_t dim;
        if (read_u64(file, &dim) < 0 || dim == 0 || dim > SIZE_MAX)
            return -1;
        dims[i] = (size_t)dim;
    }
    if (checked_tensor_count(dims, rank, &count) < 0 ||
        count != disk_count || count > SIZE_MAX / sizeof(float) ||
        neurax_tensor_alloc(tensor, dims, rank) < 0)
        return -1;

    if (flags & NXB_INITIALIZER) {
        if (read_f32_array(file, tensor->data, count) < 0)
            return -1;
    }
    return 0;
}

static int read_node(FILE *file, neurax_model_t *model, size_t index)
{
    uint8_t op, input_count;
    uint16_t reserved;
    uint32_t output, inputs[3];
    neurax_node_t *node = &model->nodes[index];

    if (read_u8(file, &op) < 0 || read_u8(file, &input_count) < 0 ||
        read_u16(file, &reserved) < 0 || read_u32(file, &output) < 0 ||
        input_count > 3 || reserved != 0 || op > NEURAX_OP_FPGA_MAXPOOL)
        return -1;
    for (size_t i = 0; i < 3; ++i)
        if (read_u32(file, &inputs[i]) < 0)
            return -1;

    node->op = (neurax_op_t)op;
    node->input_count = input_count;
    node->output = output;
    for (size_t i = 0; i < input_count; ++i)
        node->input[i] = inputs[i];

    switch (node->op) {
    case NEURAX_OP_LRN:
        if (read_u32_size(file, &node->attr.lrn.size) < 0 ||
            read_f32(file, &node->attr.lrn.alpha) < 0 ||
            read_f32(file, &node->attr.lrn.beta) < 0 ||
            read_f32(file, &node->attr.lrn.bias) < 0)
            return -1;
        break;
    case NEURAX_OP_GEMM: {
        uint32_t trans_a, trans_b;
        if (read_u32(file, &trans_a) < 0 || read_u32(file, &trans_b) < 0 ||
            trans_a > 1 || trans_b > 1 ||
            read_f32(file, &node->attr.gemm.alpha) < 0 ||
            read_f32(file, &node->attr.gemm.beta) < 0)
            return -1;
        node->attr.gemm.trans_a = (int)trans_a;
        node->attr.gemm.trans_b = (int)trans_b;
        break;
    }
    case NEURAX_OP_SOFTMAX:
        if (read_i64(file, &node->attr.softmax.axis) < 0)
            return -1;
        break;
    case NEURAX_OP_RESHAPE: {
        uint32_t rank, allowzero;
        int64_t *dims;
        if (read_u32(file, &rank) < 0 || read_u32(file, &allowzero) < 0 ||
            rank == 0 || rank > NXB_MAX_RANK || allowzero > 1)
            return -1;
        dims = malloc((size_t)rank * sizeof(*dims));
        if (!dims)
            return -1;
        for (size_t i = 0; i < rank; ++i) {
            if (read_i64(file, &dims[i]) < 0 || dims[i] < -1) {
                free(dims);
                return -1;
            }
        }
        model->reshape_dims[index] = dims;
        node->attr.reshape.dims = dims;
        node->attr.reshape.rank = rank;
        node->attr.reshape.allowzero = (int)allowzero;
        break;
    }
    case NEURAX_OP_FPGA_CONV: {
        size_t *values[] = {
            &node->attr.conv.geometry.groups,
            &node->attr.conv.geometry.kernel_height,
            &node->attr.conv.geometry.kernel_width,
            &node->attr.conv.geometry.stride_height,
            &node->attr.conv.geometry.stride_width,
            &node->attr.conv.geometry.dilation_height,
            &node->attr.conv.geometry.dilation_width,
            &node->attr.conv.geometry.pad_top,
            &node->attr.conv.geometry.pad_left,
            &node->attr.conv.geometry.pad_bottom,
            &node->attr.conv.geometry.pad_right,
            &node->attr.conv.tile_input_height,
            &node->attr.conv.tile_input_width,
            &node->attr.conv.channel_limit,
            &node->attr.conv.ram_word_capacity
        };
        for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
            if (read_u32_size(file, values[i]) < 0)
                return -1;
        break;
    }
    case NEURAX_OP_FPGA_MAXPOOL: {
        size_t *values[] = {
            &node->attr.pool.window, &node->attr.pool.stride,
            &node->attr.pool.dilation, &node->attr.pool.pad_top,
            &node->attr.pool.pad_left, &node->attr.pool.pad_bottom,
            &node->attr.pool.pad_right
        };
        uint32_t ceil_mode;
        for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
            if (read_u32_size(file, values[i]) < 0)
                return -1;
        if (read_u32(file, &ceil_mode) < 0 || ceil_mode > 1)
            return -1;
        node->attr.pool.ceil_mode = (int)ceil_mode;
        break;
    }
    case NEURAX_OP_DROPOUT:
    case NEURAX_OP_FPGA_RELU:
        break;
    default:
        return -1;
    }
    return 0;
}

static int read_index_array(FILE *file, size_t *indices,
                            size_t count, size_t tensor_count)
{
    for (size_t i = 0; i < count; ++i) {
        uint32_t index;
        if (read_u32(file, &index) < 0 || index >= tensor_count)
            return -1;
        indices[i] = index;
    }
    return 0;
}

void neurax_model_release(neurax_model_t *model)
{
    if (!model)
        return;
    if (model->tensors) {
        for (size_t i = 0; i < model->graph.tensor_count; ++i)
            neurax_tensor_release(&model->tensors[i]);
    }
    if (model->reshape_dims) {
        for (size_t i = 0; i < model->graph.node_count; ++i)
            free(model->reshape_dims[i]);
    }
    free(model->reshape_dims);
    free(model->outputs);
    free(model->inputs);
    free(model->nodes);
    free(model->tensors);
    free(model);
}

int neurax_model_load(const char *path, neurax_model_t **model_out)
{
    FILE *file;
    uint8_t magic[4];
    uint32_t version, tensor_count, node_count, input_count, output_count, reserved;
    neurax_model_t *model = NULL;
    int result = -1;

    if (!path || !model_out)
        return -1;
    *model_out = NULL;
    file = fopen(path, "rb");
    if (!file)
        return -1;

    if (read_bytes(file, magic, sizeof(magic)) < 0 ||
        memcmp(magic, "NXB1", sizeof(magic)) != 0 ||
        read_u32(file, &version) < 0 || read_u32(file, &tensor_count) < 0 ||
        read_u32(file, &node_count) < 0 || read_u32(file, &input_count) < 0 ||
        read_u32(file, &output_count) < 0 || read_u32(file, &reserved) < 0 ||
        version != 1 || reserved != 0 || tensor_count == 0 ||
        tensor_count > NXB_MAX_TENSORS || node_count > NXB_MAX_NODES ||
        input_count > NXB_MAX_IO || output_count == 0 ||
        output_count > NXB_MAX_IO || input_count > tensor_count ||
        output_count > tensor_count)
        goto cleanup;

    model = calloc(1, sizeof(*model));
    if (!model)
        goto cleanup;
    model->tensors = calloc(tensor_count, sizeof(*model->tensors));
    model->nodes = node_count ? calloc(node_count, sizeof(*model->nodes)) : NULL;
    model->reshape_dims = node_count ? calloc(node_count, sizeof(*model->reshape_dims)) : NULL;
    model->inputs = input_count ? malloc((size_t)input_count * sizeof(*model->inputs)) : NULL;
    model->outputs = malloc((size_t)output_count * sizeof(*model->outputs));
    if (!model->tensors || (node_count && (!model->nodes || !model->reshape_dims)) ||
        (input_count && !model->inputs) || !model->outputs)
        goto cleanup;

    model->graph.tensor_count = tensor_count;
    model->graph.node_count = node_count;
    model->input_count = input_count;
    model->output_count = output_count;

    for (size_t i = 0; i < tensor_count; ++i)
        if (read_tensor(file, &model->tensors[i]) < 0)
            goto cleanup;
    for (size_t i = 0; i < node_count; ++i)
        if (read_node(file, model, i) < 0)
            goto cleanup;
    if (read_index_array(file, model->inputs, input_count, tensor_count) < 0 ||
        read_index_array(file, model->outputs, output_count, tensor_count) < 0)
        goto cleanup;

    for (size_t i = 0; i < node_count; ++i) {
        const neurax_node_t *node = &model->nodes[i];
        if (node->output >= tensor_count)
            goto cleanup;
        for (size_t j = 0; j < node->input_count; ++j)
            if (node->input[j] >= tensor_count)
                goto cleanup;
    }
    if (fgetc(file) != EOF)
        goto cleanup;

    model->graph.tensors = model->tensors;
    model->graph.nodes = model->nodes;
    *model_out = model;
    model = NULL;
    result = 0;

cleanup:
    neurax_model_release(model);
    fclose(file);
    return result;
}

neurax_graph_t *neurax_model_graph(neurax_model_t *model)
{
    return model ? &model->graph : NULL;
}

size_t neurax_model_input_count(const neurax_model_t *model)
{
    return model ? model->input_count : 0;
}

size_t neurax_model_output_count(const neurax_model_t *model)
{
    return model ? model->output_count : 0;
}

size_t neurax_model_input_tensor(const neurax_model_t *model, size_t index)
{
    return model && index < model->input_count ? model->inputs[index] : SIZE_MAX;
}

size_t neurax_model_output_tensor(const neurax_model_t *model, size_t index)
{
    return model && index < model->output_count ? model->outputs[index] : SIZE_MAX;
}
