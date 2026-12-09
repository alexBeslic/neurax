#define _POSIX_C_SOURCE 200809L
#include "neurax_model.h"
#include "neurax_uio_backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *operation_name(neurax_op_t op)
{
    switch (op) {
    case NEURAX_OP_LRN: return "LRN";
    case NEURAX_OP_GEMM: return "Gemm";
    case NEURAX_OP_SOFTMAX: return "Softmax";
    case NEURAX_OP_DROPOUT: return "Dropout/Identity";
    case NEURAX_OP_RESHAPE: return "Reshape/Flatten";
    case NEURAX_OP_FPGA_CONV: return "Conv";
    case NEURAX_OP_FPGA_RELU: return "Relu";
    case NEURAX_OP_FPGA_MAXPOOL: return "MaxPool";
    default: return "unknown";
    }
}

static int read_tensor_file(const char *path, float *data, size_t count)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "cannot open input %s: %s\n", path, strerror(errno));
        return -1;
    }
    const size_t read_count = fread(data, sizeof(*data), count, file);
    const int extra = fgetc(file);
    const int failed = read_count != count || extra != EOF || ferror(file);
    fclose(file);
    if (failed) {
        fprintf(stderr, "input must contain exactly %zu float32 values\n", count);
        return -1;
    }
    return 0;
}

static int write_tensor_file(const char *path, const float *data, size_t count)
{
    FILE *file = fopen(path, "wb");
    if (!file) {
        fprintf(stderr, "cannot open output %s: %s\n", path, strerror(errno));
        return -1;
    }
    const size_t written = fwrite(data, sizeof(*data), count, file);
    int failed = written != count;
    if (fclose(file) != 0)
        failed = 1;
    if (failed) {
        fprintf(stderr, "failed writing output %s\n", path);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    neurax_model_t *model = NULL;
    void *backend = NULL;
    int result = 1;
    if (argc != 5 || (strcmp(argv[4], "swap") != 0 &&
                       strcmp(argv[4], "native") != 0)) {
        fprintf(stderr,
                "usage: %s model.nxb input.f32 output.f32 {swap|native}\n"
                "input/output files contain contiguous float32 values in the ONNX tensor shape\n",
                argv[0]);
        return 2;
    }
    fprintf(stderr, "[runner] loading model bundle %s\n", argv[1]);
    if (neurax_model_load(argv[1], &model) < 0) {
        fprintf(stderr, "failed to load model bundle %s\n", argv[1]);
        goto done;
    }
    if (neurax_model_input_count(model) != 1 ||
        neurax_model_output_count(model) != 1) {
        fprintf(stderr, "runner currently requires exactly one model input and output\n");
        goto done;
    }

    const size_t input_id = neurax_model_input_tensor(model, 0);
    const size_t output_id = neurax_model_output_tensor(model, 0);
    neurax_graph_t *graph = neurax_model_graph(model);
    if (input_id >= graph->tensor_count || output_id >= graph->tensor_count) {
        fprintf(stderr, "model input/output index is invalid\n");
        goto done;
    }
    neurax_tensor_t *input = &graph->tensors[input_id];
    neurax_tensor_t *output = &graph->tensors[output_id];
    fprintf(stderr, "[runner] reading %zu float32 input values from %s\n",
            input->count, argv[2]);
    if (read_tensor_file(argv[2], input->data, input->count) < 0)
        goto done;

    fprintf(stderr, "[runner] opening UIO/mSGDMA backend\n");
    fflush(stderr);
    backend = neurax_uio_backend_open(strcmp(argv[4], "swap") == 0);
    if (!backend) {
        fprintf(stderr, "failed to open neurax-msgdma UIO backend\n");
        goto done;
    }
    fprintf(stderr, "[runner] UIO ready; executing model graph\n");
    fflush(stderr);
    graph->fpga_execute = neurax_uio_backend_execute;
    graph->fpga_user = backend;
    graph->fpga_conv_execute = neurax_uio_backend_conv_tile;
    graph->fpga_conv_user = backend;

    size_t failed_node;
    if (neurax_graph_run(graph, &failed_node) < 0) {
        if (failed_node < graph->node_count) {
            fprintf(stderr, "execution failed at graph node %zu (%s)\n",
                    failed_node, operation_name(graph->nodes[failed_node].op));
        } else {
            fprintf(stderr, "execution failed at graph node %zu\n", failed_node);
        }
        goto done;
    }
    fprintf(stderr, "[runner] writing %zu float32 output values to %s\n",
            output->count, argv[3]);
    if (write_tensor_file(argv[3], output->data, output->count) < 0)
        goto done;
    result = 0;
    fprintf(stderr, "model execution completed (%zu output values)\n",
            output->count);

done:
    neurax_uio_backend_close(backend);
    neurax_model_release(model);
    return result;
}
