#include "../software/onnx/neurax_model.h"

#include <math.h>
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
    CHECK(neurax_model_input_count(model) == 1);
    CHECK(neurax_model_output_count(model) == 1);

    neurax_graph_t *graph = neurax_model_graph(model);
    const size_t input_id = neurax_model_input_tensor(model, 0);
    const size_t output_id = neurax_model_output_tensor(model, 0);
    CHECK(input_id < graph->tensor_count && output_id < graph->tensor_count);
    CHECK(graph->tensors[input_id].count == 2);
    CHECK(graph->tensors[output_id].count == 3);
    graph->tensors[input_id].data[0] = 1.0f;
    graph->tensors[input_id].data[1] = 2.0f;

    size_t failed_node;
    CHECK(neurax_graph_run(graph, &failed_node) == 0);
    const float expected[] = {
        0.09003057f, 0.24472847f, 0.66524096f
    };
    for (size_t i = 0; i < 3; ++i)
        CHECK(fabsf(graph->tensors[output_id].data[i] - expected[i]) < 1e-6f);

    neurax_model_release(model);
    puts("Neurax model bundle tests: PASS");
    return 0;
}
