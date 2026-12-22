/**
 * @file neurax_test_pooling.c
 * @brief Board regression for all four supported 2x2 pooling modes.
 *
 * Builds a deterministic signed Q24.8 image, marks the output region with a
 * sentinel, and runs MAX, AVERAGE, MIN, and SUM in separate accelerator
 * operations. Each FPGA output is compared with the CPU reference.
 */
#define _POSIX_C_SOURCE 200809L
#include "../../bsp/neurax_bsp.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define HEIGHT 100u
#define WIDTH 100u
#define WINDOW 2u
#define STRIDE 2u
#define OUTPUT_SENTINEL 0x00005A5Au
#define OPERATION_TIMEOUT_US 50000000u
#define OUT_H (((HEIGHT - WINDOW) / STRIDE) + 1u)
#define OUT_W (((WIDTH - WINDOW) / STRIDE) + 1u)

/** Generate deterministic integer-valued Q24.8 samples. */
static int32_t input_value(uint32_t index)
{
    return ((int32_t)(index % 17u) - 8) * 256;
}

/** Compute the expected result for one output window and pooling type. */
static int32_t reference(uint32_t y, uint32_t x, uint32_t type)
{
    const uint32_t i = (y * STRIDE) * WIDTH + x * STRIDE;
    const int32_t v[4] = { input_value(i), input_value(i + 1),
        input_value(i + WIDTH), input_value(i + WIDTH + 1) };
    int32_t sum = v[0], min = v[0], max = v[0];
    for (unsigned j = 1; j < 4; ++j) {
        sum += v[j];
        if (v[j] < min) min = v[j];
        if (v[j] > max) max = v[j];
    }
    switch (type) {
    case POOL_MAX: return max;
    case POOL_AVERAGE: return sum / 4;
    case POOL_MIN: return min;
    case POOL_SUM: return sum;
    default: return 0;
    }
}

/** Upload the image, run each mode, and report RAM/reference mismatches. */
int main(void)
{
    neurax_bsp_t bsp;
    struct neurax_ram_layout layout;
    uint32_t *tx = NULL, *rx = NULL;
    int result = 1;

    printf("=== Neurax pooling test ===\n");
    if (neurax_bsp_init(&bsp) < 0) {
        fprintf(stderr, "BSP initialization failed\n");
        return 1;
    }
    if (neurax_check_id(&bsp) < 0 ||
        neurax_layout_pool(&layout, HEIGHT, WIDTH, WINDOW, STRIDE, 1, 1) < 0)
        goto done;
    tx = calloc(FPGA_RAM_WORDS, sizeof(*tx));
    rx = malloc(FPGA_RAM_BYTES);
    if (!tx || !rx) {
        perror("allocate RAM buffers");
        goto done;
    }
    for (uint32_t i = 0; i < HEIGHT * WIDTH; ++i)
        tx[layout.input_base + i] = (uint32_t)input_value(i);
    for (uint32_t i = 0; i < layout.output_words; ++i)
        tx[layout.output_base + i] = OUTPUT_SENTINEL;
    for (uint32_t i = 0; i < FPGA_RAM_WORDS; ++i)
        tx[i] = neurax_bsp_byte_swap32(tx[i]);

    if (neurax_bsp_prepare(&bsp) < 0 || neurax_set_batch_size(&bsp, 1) < 0 ||
        neurax_ram_write_words(&bsp, tx, FPGA_RAM_WORDS) < 0) {
        fprintf(stderr, "RAM upload failed\n");
        goto done;
    }
    const uint32_t types[] = { POOL_MAX, POOL_AVERAGE, POOL_MIN, POOL_SUM };
    const char *names[] = { "MAX", "AVERAGE", "MIN", "SUM" };
    bool passed = true;
    uint32_t input_errors = 0;
    for (size_t mode = 0; mode < 4; ++mode) {
        const neurax_pool_config_t config = {
            .pool_size = WINDOW, .stride = STRIDE,
            .pool_type = types[mode], .channels = 1
        };
        uint32_t status = 0;
        if (neurax_bsp_prepare(&bsp) < 0 || neurax_config_pool(&bsp, &config) < 0 ||
            neurax_set_batch_size(&bsp, 1) < 0 || neurax_start(&bsp, OP_POOLING) < 0 ||
            neurax_wait_done_timeout(&bsp, OPERATION_TIMEOUT_US, &status, NULL) < 0 ||
            neurax_ram_read_words(&bsp, 0, FPGA_RAM_WORDS, rx) < 0) {
            fprintf(stderr, "%s operation/readback failed (STATUS=0x%08x)\n", names[mode], status);
            passed = false;
            break;
        }
        uint32_t output_errors = 0, untouched = 0;
        if (mode == 0) {
            for (uint32_t i = 0; i < HEIGHT * WIDTH; ++i)
                input_errors += rx[i] != neurax_bsp_byte_swap32((uint32_t)input_value(i));
        }
        for (uint32_t y = 0; y < OUT_H; ++y) {
            for (uint32_t x = 0; x < OUT_W; ++x) {
                const uint32_t actual = rx[layout.output_base + y * OUT_W + x];
                const uint32_t expected = neurax_bsp_byte_swap32((uint32_t)reference(y, x, types[mode]));
                if (actual == neurax_bsp_byte_swap32(OUTPUT_SENTINEL)) ++untouched;
                else if (actual != expected) ++output_errors;
            }
        }
        const bool mode_passed = output_errors == 0 && untouched == 0;
        printf("%s pooling: %s (%u mismatches, %u untouched)\n", names[mode],
               mode_passed ? "PASS" : "FAIL", output_errors, untouched);
        passed = passed && mode_passed;
    }
    if (input_errors != 0) {
        printf("Input RAM integrity: FAIL (%u mismatches)\n", input_errors);
        passed = false;
    }
    result = passed ? 0 : 1;

done:
    free(rx);
    free(tx);
    neurax_bsp_deinit(&bsp);
    return result;
}
