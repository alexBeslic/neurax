#include "../software/driver/uio/neurax_ram_layout.h"

#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main(void)
{
    struct neurax_ram_layout layout;

    CHECK(FPGA_ACTIVATION_MAX_CHUNK_WORDS == 32768u);
    CHECK(neurax_layout_activation(&layout,
                                   FPGA_ACTIVATION_MAX_CHUNK_WORDS) == 0);
    CHECK(layout.input_base == 0);
    CHECK(layout.input_words == FPGA_ACTIVATION_MAX_CHUNK_WORDS);
    CHECK(layout.output_base == FPGA_ACTIVATION_MAX_CHUNK_WORDS);
    CHECK(layout.output_words == FPGA_ACTIVATION_MAX_CHUNK_WORDS);
    CHECK(layout.end_word == FPGA_RAM_WORDS);
    CHECK(neurax_layout_activation(&layout,
                                   FPGA_ACTIVATION_MAX_CHUNK_WORDS + 1u) < 0);
    puts("Neurax activation RAM layout tests: PASS");
    return 0;
}
