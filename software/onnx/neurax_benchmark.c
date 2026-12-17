#define _POSIX_C_SOURCE 200809L
#include "neurax_model.h"
#include "neurax_uio_backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double elapsed_seconds(const struct timespec *start,
                              const struct timespec *end)
{
    return (double)(end->tv_sec - start->tv_sec) +
           (double)(end->tv_nsec - start->tv_nsec) / 1000000000.0;
}

static int read_tensor_file(const char *path, float *data, size_t count)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "cannot open input %s: %s\n", path, strerror(errno));
        return -1;
    }
    size_t read_count = fread(data, sizeof(*data), count, file);
    int extra = fgetc(file);
    int failed = read_count != count || extra != EOF || ferror(file);
    fclose(file);
    if (failed) {
        fprintf(stderr, "input must contain exactly %zu float32 values\n", count);
        return -1;
    }
    return 0;
}

static int run_one_mode(const char *model_path, const char *input_path,
                        size_t iterations, int cpu, int byte_swap,
                        double *average_seconds)
{
    neurax_model_t *model = NULL;
    void *backend = NULL;
    size_t failed_node;
    int result = -1;

    if (neurax_model_load(model_path, &model) < 0)
        return -1;
    neurax_graph_t *graph = neurax_model_graph(model);
    if (neurax_model_input_count(model) != 1 ||
        neurax_model_output_count(model) != 1)
        goto done;

    size_t input_id = neurax_model_input_tensor(model, 0);
    if (input_id >= graph->tensor_count)
        goto done;
    neurax_tensor_t *input = &graph->tensors[input_id];
    if (read_tensor_file(input_path, input->data, input->count) < 0)
        goto done;

    if (cpu) {
        graph->cpu_fallback = 1;
    } else {
        backend = neurax_uio_backend_open(byte_swap);
        if (!backend)
            goto done;
        graph->fpga_execute = neurax_uio_backend_execute;
        graph->fpga_user = backend;
        graph->fpga_conv_execute = neurax_uio_backend_conv_tile;
        graph->fpga_conv_user = backend;
    }

    if (neurax_graph_run(graph, &failed_node) < 0)
        goto done;

    double total = 0.0;
    for (size_t i = 0; i < iterations; ++i) {
        struct timespec start, end;
        clock_gettime(CLOCK_MONOTONIC, &start);
        if (neurax_graph_run(graph, &failed_node) < 0)
            goto done;
        clock_gettime(CLOCK_MONOTONIC, &end);
        total += elapsed_seconds(&start, &end);
    }
    *average_seconds = total / (double)iterations;
    result = 0;

done:
    neurax_uio_backend_close(backend);
    neurax_model_release(model);
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 4 && argc != 5) {
        fprintf(stderr,
                "usage: %s model.nxb input.f32 iterations [swap|native]\n"
                "native = byte order only for the FPGA mode\n",
                argv[0]);
        return 2;
    }

    char *end = NULL;
    unsigned long iterations_ul = strtoul(argv[3], &end, 10);
    if (!end || *end != '\0' || iterations_ul == 0) {
        fprintf(stderr, "iterations must be a positive integer\n");
        return 2;
    }
    size_t iterations = (size_t)iterations_ul;

    const char *mode = argc == 5 ? argv[4] : "native";
    if (strcmp(mode, "swap") != 0 && strcmp(mode, "native") != 0) {
        fprintf(stderr, "last argument must be swap or native\n");
        return 2;
    }

    double cpu_seconds = 0.0;
    if (run_one_mode(argv[1], argv[2], iterations, 1, 0,
                     &cpu_seconds) < 0) {
        fprintf(stderr, "CPU benchmark failed\n");
        return 1;
    }

    double fpga_seconds = 0.0;
    if (run_one_mode(argv[1], argv[2], iterations, 0,
                     strcmp(mode, "swap") == 0, &fpga_seconds) < 0) {
        fprintf(stderr, "CPU+FPGA benchmark failed\n");
        return 1;
    }

    printf("mode,avg_seconds,iterations\n");
    printf("cpu,%.9f,%zu\n", cpu_seconds, iterations);
    printf("cpu_fpga,%.9f,%zu\n", fpga_seconds, iterations);
    printf("speedup,%.3f,-\n",
           fpga_seconds > 0.0 ? cpu_seconds / fpga_seconds : 0.0);
    return 0;
}
