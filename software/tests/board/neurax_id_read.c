/**
 * @file neurax_id_read.c
 * @brief Read and validate the Neurax magic ID without initializing DMA.
 *
 * Uses the BSP's bridge-only probe, so it does not open coherent DMA buffers or
 * reset mSGDMA engines. Useful for checking FPGA presence and register mapping.
 */
#include "../../bsp/neurax_bsp.h"

#include <inttypes.h>
#include <stdio.h>

/** Print the ID value and return failure if it differs from NEURAX_MAGIC_ID. */
int main(void)
{
    uint32_t id = 0;
    if (neurax_bsp_read_magic_id(&id) < 0) {
        fprintf(stderr, "Could not read the Neurax magic ID\n");
        return 1;
    }

    printf("Neurax ID: 0x%08" PRIx32 "%s\n", id,
           id == NEURAX_MAGIC_ID ? " (valid)" : " (unexpected)");
    return id == NEURAX_MAGIC_ID ? 0 : 1;
}
