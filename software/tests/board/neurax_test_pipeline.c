/**
 * @file neurax_test_pipeline.c
 * @brief Sequential integration regressions for Conv, ReLU, and pooling.
 *
 * Runs selectable Conv->ReLU->MAX, ReLU->MIN, and Conv->SUM cases. After each
 * stage the result is read from FPGA RAM, byte-order decoded, checked against
 * a CPU reference, and fed into the next stage.
 */
#define _POSIX_C_SOURCE 200809L
#include "../../bsp/neurax_bsp.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEIGHT 100u
#define WIDTH 100u
#define WORDS (HEIGHT * WIDTH)
#define ACT_WORDS 4000u
#define WINDOW 2u
#define STRIDE 2u
#define POOL_H (((HEIGHT - WINDOW) / STRIDE) + 1u)
#define POOL_W (((WIDTH - WINDOW) / STRIDE) + 1u)
#define POOL_WORDS (POOL_H * POOL_W)
#define TIMEOUT_US 50000000u
#define WEIGHT_Q24_8 512

enum pipeline_case { CASE_CONV_ACT_POOL, CASE_ACT_POOL, CASE_CONV_POOL };

static int32_t input_value(uint32_t index)
{
    return ((int32_t)(index % 31u) - 15) * 256;
}

/** Encode a complete logical RAM image using the board's tested byte order. */
static int upload_image(neurax_bsp_t *bsp, const uint32_t *image)
{
    uint32_t *encoded = malloc(FPGA_RAM_BYTES);
    if (!encoded) return -1;
    for (uint32_t i = 0; i < FPGA_RAM_WORDS; ++i)
        encoded[i] = neurax_bsp_byte_swap32(image[i]);
    const int result = neurax_ram_write_words(bsp, encoded, FPGA_RAM_WORDS);
    free(encoded);
    return result;
}

/** Read raw RAM words and decode the board's per-word byte reversal. */
static int read_output(neurax_bsp_t *bsp, uint32_t start, uint32_t count,
                       int32_t *output)
{
    uint32_t *raw = malloc((size_t)count * sizeof(*raw));
    if (!raw) return -1;
    const int result = neurax_ram_read_words(bsp, start, count, raw);
    if (result == 0)
        for (uint32_t i = 0; i < count; ++i)
            output[i] = (int32_t)neurax_bsp_byte_swap32(raw[i]);
    free(raw);
    return result;
}

/** Issue START and wait for a bounded operation completion. */
static int run_operation(neurax_bsp_t *bsp, uint32_t operation)
{
    uint32_t status = 0;
    return neurax_start(bsp, operation) == 0 &&
        neurax_wait_done_timeout(bsp, TIMEOUT_US, &status, NULL) == 0 ? 0 : -1;
}

static int compare(const char *label, const int32_t *actual,
                   const int32_t *expected, uint32_t count)
{
    uint32_t errors = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (actual[i] != expected[i]) {
            if (errors < 8)
                fprintf(stderr, "%s[%u]: got %" PRId32 ", expected %" PRId32 "\n",
                        label, i, actual[i], expected[i]);
            ++errors;
        }
    }
    printf("%s: %s (%u/%u mismatches)\n", label,
           errors == 0 ? "PASS" : "FAIL", errors, count);
    return errors == 0 ? 0 : -1;
}

static int run_conv(neurax_bsp_t *bsp, uint32_t *image)
{
    struct neurax_ram_layout layout;
    int32_t actual[WORDS];
    int32_t expected[WORDS];
    if (neurax_layout_conv(&layout, HEIGHT, WIDTH, 1, 1, 0, 1, 1, 1) < 0)
        return -1;
    memset(image, 0, FPGA_RAM_BYTES);
    for (uint32_t i = 0; i < WORDS; ++i)
        image[i] = (uint32_t)input_value(i);
    image[layout.weight_base] = WEIGHT_Q24_8;
    const neurax_conv_config_t config = { 1, 1, 0, 1, 1 };
    if (neurax_bsp_prepare(bsp) < 0 || neurax_set_frame_size(bsp, HEIGHT, WIDTH) < 0 ||
        neurax_config_conv(bsp, &config) < 0 || neurax_set_batch_size(bsp, 1) < 0 ||
        upload_image(bsp, image) < 0 || run_operation(bsp, OP_CONVOLUTION) < 0 ||
        read_output(bsp, layout.output_base, layout.output_words, actual) < 0)
        return -1;
    for (uint32_t i = 0; i < WORDS; ++i)
        expected[i] = input_value(i) * 2;
    if (compare("convolution", actual, expected, WORDS) < 0)
        return -1;
    for (uint32_t i = 0; i < WORDS; ++i)
        image[i] = (uint32_t)actual[i];
    return 0;
}

static int run_activation(neurax_bsp_t *bsp, uint32_t *image)
{
    struct neurax_ram_layout layout;
    int32_t actual[ACT_WORDS];
    int32_t expected[ACT_WORDS];
    if (neurax_layout_activation(&layout, ACT_WORDS) < 0)
        return -1;
    const neurax_activation_config_t config = { ACT_RELU, ACT_WORDS, 26 };
    if (neurax_bsp_prepare(bsp) < 0 || neurax_config_activation(bsp, &config) < 0 ||
        neurax_set_batch_size(bsp, 1) < 0 || upload_image(bsp, image) < 0 ||
        run_operation(bsp, OP_ACTIVATION) < 0 ||
        read_output(bsp, layout.output_base, layout.output_words, actual) < 0)
        return -1;
    for (uint32_t i = 0; i < ACT_WORDS; ++i) {
        const int32_t value = (int32_t)image[i];
        expected[i] = value > 0 ? value : 0;
    }
    if (compare("ReLU", actual, expected, ACT_WORDS) < 0)
        return -1;
    for (uint32_t i = 0; i < ACT_WORDS; ++i)
        image[i] = (uint32_t)actual[i];
    return 0;
}

static int32_t pool_reference(const uint32_t *image, uint32_t index, uint32_t type)
{
    const uint32_t y = index / POOL_W, x = index % POOL_W;
    const uint32_t i = (y * STRIDE) * WIDTH + x * STRIDE;
    const int32_t v[4] = { (int32_t)image[i], (int32_t)image[i + 1],
        (int32_t)image[i + WIDTH], (int32_t)image[i + WIDTH + 1] };
    int32_t sum = v[0], min = v[0], max = v[0];
    for (unsigned j = 1; j < 4; ++j) {
        sum += v[j];
        if (v[j] < min) min = v[j];
        if (v[j] > max) max = v[j];
    }
    return type == POOL_MAX ? max : type == POOL_MIN ? min : sum;
}

static int run_pool(neurax_bsp_t *bsp, const uint32_t *image, uint32_t type,
                    const char *name)
{
    struct neurax_ram_layout layout;
    int32_t actual[POOL_WORDS], expected[POOL_WORDS];
    if (neurax_layout_pool(&layout, HEIGHT, WIDTH, WINDOW, STRIDE, 1, 1) < 0)
        return -1;
    const neurax_pool_config_t config = { WINDOW, STRIDE, type, 1 };
    if (neurax_bsp_prepare(bsp) < 0 || neurax_config_pool(bsp, &config) < 0 ||
        neurax_set_batch_size(bsp, 1) < 0 || upload_image(bsp, image) < 0 ||
        run_operation(bsp, OP_POOLING) < 0 ||
        read_output(bsp, layout.output_base, layout.output_words, actual) < 0)
        return -1;
    for (uint32_t i = 0; i < POOL_WORDS; ++i)
        expected[i] = pool_reference(image, i, type);
    return compare(name, actual, expected, POOL_WORDS);
}

static int run_case(neurax_bsp_t *bsp, enum pipeline_case test_case)
{
    uint32_t *image = calloc(FPGA_RAM_WORDS, sizeof(*image));
    if (!image) return -1;
    int result = -1;
    if (test_case == CASE_ACT_POOL)
        for (uint32_t i = 0; i < WORDS; ++i)
            image[i] = (uint32_t)input_value(i);
    if (test_case != CASE_ACT_POOL && run_conv(bsp, image) < 0)
        goto done;
    if (test_case != CASE_CONV_POOL && run_activation(bsp, image) < 0)
        goto done;
    if (test_case == CASE_CONV_ACT_POOL)
        result = run_pool(bsp, image, POOL_MAX, "Conv->ReLU->MAX");
    else if (test_case == CASE_ACT_POOL)
        result = run_pool(bsp, image, POOL_MIN, "ReLU->MIN");
    else
        result = run_pool(bsp, image, POOL_SUM, "Conv->SUM");
done:
    free(image);
    return result;
}

/** Select and execute one pipeline or all default cases. */
int main(int argc, char **argv)
{
    enum pipeline_case cases[] = { CASE_CONV_ACT_POOL, CASE_ACT_POOL, CASE_CONV_POOL };
    const char *names[] = { "conv-act-pool", "act-pool", "conv-pool" };
    int first = 0, last = 3;
    if (argc > 2) {
        fprintf(stderr, "Usage: %s [conv-act-pool|act-pool|conv-pool]\n", argv[0]);
        return 2;
    }
    if (argc == 2) {
        bool selected = false;
        for (int i = 0; i < 3; ++i)
            if (strcmp(argv[1], names[i]) == 0) {
                first = i;
                last = i + 1;
                selected = true;
                break;
            }
        if (!selected) {
            fprintf(stderr, "Usage: %s [conv-act-pool|act-pool|conv-pool]\n", argv[0]);
            return 2;
        }
    }
    neurax_bsp_t bsp;
    if (neurax_bsp_init(&bsp) < 0) return 1;
    if (neurax_check_id(&bsp) < 0) { neurax_bsp_deinit(&bsp); return 1; }
    int result = 0;
    for (int i = first; i < last; ++i) {
        printf("=== Pipeline: %s ===\n", names[i]);
        if (run_case(&bsp, cases[i]) < 0) { result = 1; break; }
    }
    neurax_bsp_deinit(&bsp);
    return result;
}
