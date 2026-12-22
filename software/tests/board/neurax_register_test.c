/**
 * @file neurax_register_test.c
 * @brief Smoke-test readable configuration registers without starting work.
 *
 * Saves each register's original value, writes a representative configuration
 * pattern, verifies readback, and restores the previous values. Status, command,
 * RAM protocol, and magic-ID registers are deliberately not used as scratch.
 */
#include "../../bsp/neurax_bsp.h"

#include <stdbool.h>
#include <inttypes.h>
#include <stdio.h>

struct register_case {
    int index;
    uint32_t test_value;
    const char *name;
};

/** Perform the safe register round-trip test and return nonzero on mismatch. */
int main(void)
{
    static const struct register_case cases[] = {
        { REG_CONFIG, (2u << 16) | 3u, "frame config" },
        { REG_CONV_CONFIG_0, (1u << 24) | 1u, "convolution config 0" },
        { REG_CONV_CONFIG_1, (1u << 8) | 1u, "convolution config 1" },
        { REG_POOL_CONFIG, (1u << 24) | (POOL_MAX << 16) | (1u << 8) | 2u,
          "pooling config" },
        { REG_ACTIVATION_CONFIG, (2u << 8) | ACT_LINEAR, "activation config" },
        { REG_ACTIVATION_ALPHA, 26u, "activation alpha" },
        { REG_BATCH_SIZE, 2u, "batch size" }
    };
    uint32_t original[sizeof(cases) / sizeof(cases[0])];
    int result = 0;
    neurax_bsp_t bsp;

    if (neurax_bsp_init(&bsp) < 0) {
        fprintf(stderr, "Could not initialize BSP register access\n");
        return 1;
    }
    if (neurax_check_id(&bsp) < 0) {
        neurax_bsp_deinit(&bsp);
        return 1;
    }

    printf("Safe configuration-register read/write test (no accelerator START)\n");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        original[i] = neurax_reg_read(&bsp, cases[i].index);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        neurax_reg_write(&bsp, cases[i].index, cases[i].test_value);
        const uint32_t actual = neurax_reg_read(&bsp, cases[i].index);
        const bool passed = actual == cases[i].test_value;
        printf("%-24s wrote 0x%08" PRIx32 ", read 0x%08" PRIx32 ": %s\n",
               cases[i].name, cases[i].test_value, actual,
               passed ? "PASS" : "FAIL");
        if (!passed)
            result = 1;
    }

    /* Restore prior settings; no operation is started and DATA_* is untouched. */
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        neurax_reg_write(&bsp, cases[i].index, original[i]);
    neurax_bsp_deinit(&bsp);
    return result;
}
