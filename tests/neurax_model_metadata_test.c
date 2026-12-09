#include "../software/onnx/neurax_model.h"

#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main(int argc, char **argv)
{
    neurax_model_t *model = NULL;
    CHECK(argc == 2);
    CHECK(neurax_model_load(argv[1], &model) == 0);
    neurax_graph_t *graph = neurax_model_graph(model);
    CHECK(graph->node_count == 8);
    CHECK(graph->nodes[0].op == NEURAX_OP_FPGA_CONV);
    CHECK(graph->nodes[0].attr.conv.geometry.groups == 1);
    CHECK(graph->nodes[0].attr.conv.geometry.kernel_height == 2);
    CHECK(graph->nodes[0].attr.conv.geometry.dilation_height == 2);
    CHECK(graph->nodes[0].attr.conv.geometry.pad_left == 2);
    CHECK(graph->nodes[1].op == NEURAX_OP_FPGA_RELU);
    CHECK(graph->nodes[2].op == NEURAX_OP_LRN);
    CHECK(graph->nodes[3].op == NEURAX_OP_FPGA_MAXPOOL);
    CHECK(graph->nodes[3].attr.pool.window == 2);
    CHECK(graph->nodes[3].attr.pool.pad_bottom == 1);
    CHECK(graph->nodes[3].attr.pool.pad_right == 1);
    CHECK(graph->nodes[4].op == NEURAX_OP_RESHAPE);
    CHECK(graph->nodes[4].attr.reshape.rank == 2);
    CHECK(graph->nodes[4].attr.reshape.dims[1] == 24);
    CHECK(graph->nodes[5].op == NEURAX_OP_GEMM);
    CHECK(graph->nodes[6].op == NEURAX_OP_DROPOUT);
    CHECK(graph->nodes[7].op == NEURAX_OP_SOFTMAX);
    CHECK(neurax_model_input_count(model) == 1);
    CHECK(neurax_model_output_count(model) == 1);
    neurax_model_release(model);
    puts("Neurax full ONNX metadata tests: PASS");
    return 0;
}
