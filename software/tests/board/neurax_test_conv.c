/**
 * @file neurax_test_conv.c
 * @brief Board regression for a 3x3 edge-detection convolution.
 *
 * Loads the grayscale fixture, packs input/weights/bias into the BSP-described
 * RAM layout, runs convolution, then checks the RAM image and every output
 * against a CPU reference. The board's current byte-lane convention is applied
 * explicitly by the test rather than hidden in the BSP.
 */
#define _POSIX_C_SOURCE 200809L
#include "../../bsp/neurax_bsp.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#define INPUT_H 100u
#define INPUT_W 100u
#define KERNEL 3u
#define RAM_OUTPUT_SENTINEL 0x00005A5Au
#define OPERATION_TIMEOUT_US 50000000u
#define OUTPUT_H (((INPUT_H - KERNEL) / 1u) + 1u)
#define OUTPUT_W (((INPUT_W - KERNEL) / 1u) + 1u)

static int load_input(uint8_t *pixels, size_t count)
{
    FILE *file = fopen("input_pixels.bin", "rb");
    if (!file)
        file = fopen("../../driver/uio/input_pixels.bin", "rb");
    if (!file)
        file = fopen("software/driver/uio/input_pixels.bin", "rb");
    if (!file) {
        fprintf(stderr, "Cannot open input_pixels.bin; prepare it from input.png with tests/neurax_uio_edge_image.py.\n");
        return -1;
    }
    const size_t read_count = fread(pixels, 1, count, file);
    const int extra = fgetc(file);
    fclose(file);
    if (read_count != count || extra != EOF) {
        fprintf(stderr, "input_pixels.bin must contain exactly %zu grayscale pixels.\n", count);
        return -1;
    }
    return 0;
}

/** Compute the signed Q24.8 center-minus-neighbors reference result. */
static int32_t reference(const uint8_t *pixels, uint32_t y, uint32_t x)
{
    const int center = pixels[(y + 1u) * INPUT_W + x + 1u];
    const int neighbors = pixels[y * INPUT_W + x + 1u] +
        pixels[(y + 1u) * INPUT_W + x] + pixels[(y + 1u) * INPUT_W + x + 2u] +
        pixels[(y + 2u) * INPUT_W + x + 1u];
    return (4 * center - neighbors) * 256;
}

/** Save all raw RAM words to res.txt for post-failure inspection. */
static int save_readback(const uint32_t *words)
{
    FILE *file = fopen("res.txt", "w");
    if (!file) {
        perror("fopen res.txt");
        return -1;
    }
    for (uint32_t i = 0; i < FPGA_RAM_WORDS; ++i)
        if (fprintf(file, "Read at %u: 0x%08" PRIx32 "\n", i, words[i]) < 0) {
            fclose(file);
            return -1;
        }
    return fclose(file) == 0 ? 0 : -1;
}

/** Run the board workload; returns nonzero for setup, hardware, or compare errors. */
int main(void)
{
    neurax_bsp_t bsp;
    struct neurax_ram_layout layout;
    uint8_t pixels[INPUT_H * INPUT_W];
    uint32_t *tx = NULL, *rx = NULL;
    int result = 1;

    printf("=== Neurax image convolution test ===\n");
    if (neurax_bsp_init(&bsp) < 0) {
        fprintf(stderr, "BSP initialization failed\n");
        return 1;
    }
    if (neurax_check_id(&bsp) < 0 ||
        neurax_layout_conv(&layout, INPUT_H, INPUT_W, KERNEL, 1, 0, 1, 1, 1) < 0 ||
        load_input(pixels, sizeof(pixels)) < 0)
        goto done;

    tx = calloc(FPGA_RAM_WORDS, sizeof(*tx));
    rx = malloc(FPGA_RAM_BYTES);
    if (!tx || !rx) {
        perror("allocate RAM buffers");
        goto done;
    }
    static const int32_t weights[9] = { 0, -256, 0, -256, 1024, -256, 0, -256, 0 };
    for (uint32_t i = 0; i < layout.input_words; ++i)
        tx[layout.input_base + i] = (uint32_t)pixels[i] << 8;
    for (uint32_t i = 0; i < layout.weight_words; ++i)
        tx[layout.weight_base + i] = (uint32_t)weights[i];
    for (uint32_t i = 0; i < layout.output_words; ++i)
        tx[layout.output_base + i] = RAM_OUTPUT_SENTINEL;
    for (uint32_t i = 0; i < FPGA_RAM_WORDS; ++i)
        tx[i] = neurax_bsp_byte_swap32(tx[i]);

    const neurax_conv_config_t config = {
        .kernel_size = KERNEL, .stride = 1, .padding = 0,
        .input_channels = 1, .output_channels = 1
    };
    if (neurax_bsp_prepare(&bsp) < 0 ||
        neurax_set_frame_size(&bsp, INPUT_H, INPUT_W) < 0 ||
        neurax_config_conv(&bsp, &config) < 0 ||
        neurax_set_batch_size(&bsp, 1) < 0 ||
        neurax_ram_write_words(&bsp, tx, FPGA_RAM_WORDS) < 0) {
        fprintf(stderr, "Conv setup or RAM upload failed\n");
        goto done;
    }
    uint32_t status = 0, cycles = 0;
    if (neurax_start(&bsp, OP_CONVOLUTION) < 0 ||
        neurax_wait_done_timeout(&bsp, OPERATION_TIMEOUT_US, &status, &cycles) < 0) {
        fprintf(stderr, "Conv failed (STATUS=0x%08x)\n", status);
        goto done;
    }
    printf("FPGA cycles: %u\n", cycles);
    if (neurax_ram_read_words(&bsp, 0, FPGA_RAM_WORDS, rx) < 0) {
        fprintf(stderr, "RAM readback failed\n");
        goto done;
    }

    uint32_t input_errors = 0, weight_errors = 0, output_errors = 0;
    for (uint32_t i = 0; i < layout.input_words; ++i)
        input_errors += rx[layout.input_base + i] != neurax_bsp_byte_swap32((uint32_t)pixels[i] << 8);
    for (uint32_t i = 0; i < layout.weight_words; ++i)
        weight_errors += rx[layout.weight_base + i] != neurax_bsp_byte_swap32((uint32_t)weights[i]);
    for (uint32_t i = 0; i < layout.output_words; ++i) {
        const int32_t expected = reference(pixels, i / OUTPUT_W, i % OUTPUT_W);
        output_errors += rx[layout.output_base + i] != neurax_bsp_byte_swap32((uint32_t)expected);
    }
    result = input_errors == 0 && weight_errors == 0 && output_errors == 0 ? 0 : 1;
    printf("Convolution %s: input=%u weight=%u output=%u mismatches\n",
           result == 0 ? "PASS" : "FAIL", input_errors, weight_errors, output_errors);
    if (save_readback(rx) < 0)
        result = 1;

done:
    free(rx);
    free(tx);
    neurax_bsp_deinit(&bsp);
    return result;
}
