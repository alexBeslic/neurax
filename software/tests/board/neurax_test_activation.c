/**
 * @file neurax_test_activation.c
 * @brief Board regression for elementwise ReLU and Linear activation.
 *
 * Uploads signed Q24.8 values and sentinel-filled output RAM, executes both
 * activation modes, then checks input preservation, output values, and that no
 * output location was left untouched.
 */
#define _POSIX_C_SOURCE 200809L
#include "../../bsp/neurax_bsp.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define TENSOR_SIZE 4096u
#define OUTPUT_SENTINEL 0x00005A5Au
#define OPERATION_TIMEOUT_US 50000000u

/** Repeat edge-case Q24.8 values including both signed 32-bit extremes. */
static int32_t input_value(uint32_t index)
{
    static const int32_t pattern[] = { 0, 256, -256, 512, -512, INT32_MAX, INT32_MIN, -1 };
    return pattern[index % (sizeof(pattern) / sizeof(pattern[0]))];
}

/** Run both activation modes and return failure if any RAM check disagrees. */
int main(void)
{
    neurax_bsp_t bsp;
    struct neurax_ram_layout layout;
    uint32_t *tx = NULL, *rx = NULL;
    int result = 1;

    printf("=== Neurax ReLU/Linear activation test ===\n");
    if (neurax_bsp_init(&bsp) < 0) {
        fprintf(stderr, "BSP initialization failed\n");
        return 1;
    }
    if (neurax_check_id(&bsp) < 0 || neurax_layout_activation(&layout, TENSOR_SIZE) < 0)
        goto done;
    tx = calloc(FPGA_RAM_WORDS, sizeof(*tx));
    rx = malloc(FPGA_RAM_BYTES);
    if (!tx || !rx) {
        perror("allocate RAM buffers");
        goto done;
    }
    for (uint32_t i = 0; i < TENSOR_SIZE; ++i) {
        tx[layout.input_base + i] = (uint32_t)input_value(i);
        tx[layout.output_base + i] = OUTPUT_SENTINEL;
    }
    for (uint32_t i = 0; i < FPGA_RAM_WORDS; ++i)
        tx[i] = neurax_bsp_byte_swap32(tx[i]);

    neurax_activation_config_t config = {
        .activation_type = ACT_RELU, .tensor_size = TENSOR_SIZE, .alpha = 26
    };
    if (neurax_bsp_prepare(&bsp) < 0 || neurax_set_batch_size(&bsp, 1) < 0 ||
        neurax_config_activation(&bsp, &config) < 0 ||
        neurax_ram_write_words(&bsp, tx, FPGA_RAM_WORDS) < 0) {
        fprintf(stderr, "Activation setup or RAM upload failed\n");
        goto done;
    }

    const uint32_t types[] = { ACT_RELU, ACT_LINEAR };
    const char *names[] = { "ReLU", "Linear" };
    bool passed = true;
    for (size_t mode = 0; mode < 2; ++mode) {
        config.activation_type = types[mode];
        uint32_t status = 0;
        if (neurax_bsp_prepare(&bsp) < 0 || neurax_config_activation(&bsp, &config) < 0 ||
            neurax_set_batch_size(&bsp, 1) < 0 || neurax_start(&bsp, OP_ACTIVATION) < 0 ||
            neurax_wait_done_timeout(&bsp, OPERATION_TIMEOUT_US, &status, NULL) < 0 ||
            neurax_ram_read_words(&bsp, 0, FPGA_RAM_WORDS, rx) < 0) {
            fprintf(stderr, "%s operation/readback failed (STATUS=0x%08x)\n", names[mode], status);
            passed = false;
            break;
        }
        uint32_t input_errors = 0, output_errors = 0, untouched = 0;
        for (uint32_t i = 0; i < TENSOR_SIZE; ++i) {
            const int32_t input = input_value(i);
            const int32_t expected_value = types[mode] == ACT_RELU ? (input > 0 ? input : 0) : input;
            if (mode == 0 && rx[layout.input_base + i] !=
                neurax_bsp_byte_swap32((uint32_t)input))
                ++input_errors;
            const uint32_t actual = rx[layout.output_base + i];
            if (actual == neurax_bsp_byte_swap32(OUTPUT_SENTINEL))
                ++untouched;
            else if (actual != neurax_bsp_byte_swap32((uint32_t)expected_value))
                ++output_errors;
        }
        const bool mode_passed = input_errors == 0 && output_errors == 0 && untouched == 0;
        printf("%s: %s (input=%u output=%u untouched=%u)\n", names[mode],
               mode_passed ? "PASS" : "FAIL", input_errors, output_errors, untouched);
        passed = passed && mode_passed;
    }
    result = passed ? 0 : 1;

done:
    free(rx);
    free(tx);
    neurax_bsp_deinit(&bsp);
    return result;
}
