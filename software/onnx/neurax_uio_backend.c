#define _POSIX_C_SOURCE 200809L
#define NEURAX_UIO_HELPERS_ONLY
#include "../driver/uio/neurax_uio_test_conv.c"
#undef NEURAX_UIO_HELPERS_ONLY

#include "neurax_hps_ops.h"
#include "neurax_tiling.h"
#include "neurax_uio_backend.h"

#include <float.h>
#include <math.h>
#include <limits.h>

#define UIO_CMD_OP_POOLING    (1u << 1)
#define UIO_CMD_OP_ACTIVATION (2u << 1)
#define NEURAX_FPGA_CLOCK_HZ 50000000ULL

struct neurax_uio_backend {
    struct neurax_uio_ctx ctx;
    int byte_swap_words;
    size_t conv_tile_count;
    uint64_t pack_us;
    uint64_t upload_us;
    uint64_t compute_us;
    uint64_t readback_us;
    uint64_t fpga_cycles;
    size_t fpga_cycle_samples;
};

static int checked_mul_size(size_t a, size_t b, size_t *result)
{
    if (!result || (a != 0 && b > SIZE_MAX / a))
        return -1;
    *result = a * b;
    return 0;
}

static int checked_add_size(size_t a, size_t b, size_t *result)
{
    if (!result || b > SIZE_MAX - a)
        return -1;
    *result = a + b;
    return 0;
}

static int checked_product4(size_t a, size_t b, size_t c, size_t d,
                            size_t *result)
{
    size_t value;
    return checked_mul_size(a, b, &value) < 0 ||
           checked_mul_size(value, c, &value) < 0 ||
           checked_mul_size(value, d, result) < 0 ? -1 : 0;
}

static int quantize_one(float value, int32_t *result)
{
    const double scaled = (double)value * 256.0;
    if (!result || !isfinite(scaled) ||
        scaled <= (double)INT32_MIN - 0.5 ||
        scaled >= (double)INT32_MAX + 0.5)
        return -1;
    *result = (int32_t)llround(scaled);
    return 0;
}

static int quantize_scaled(float value, double scale, int32_t *result)
{
    const double scaled = (double)value * scale * 256.0;
    if (!result || !isfinite(scaled) ||
        scaled <= (double)INT32_MIN - 0.5 ||
        scaled >= (double)INT32_MAX + 0.5)
        return -1;
    *result = (int32_t)llround(scaled);
    return 0;
}

static uint32_t encode_word(uint32_t value, int byte_swap_words)
{
    return byte_swap_words ? byte_swap32(value) : value;
}

static void pause_us(uint32_t microseconds)
{
    struct timespec delay = {
        .tv_sec = microseconds / 1000000u,
        .tv_nsec = (long)(microseconds % 1000000u) * 1000L
    };
    nanosleep(&delay, NULL);
}

static int start_conv(struct neurax_uio_ctx *ctx, uint32_t kernel,
                      uint32_t stride, uint32_t input_channels,
                      uint32_t output_channels, uint32_t frame_height,
                      uint32_t frame_width, uint32_t *fpga_cycles_out)
{
    volatile uint32_t status;
    uint64_t deadline;
    uint64_t next_report;

    if (fpga_cycles_out)
        *fpga_cycles_out = 0;

    ctx->neurax->reg_cmd = 0;
    usleep_ms(1);
    ctx->neurax->reg_cmd = CMD_ENABLE;
    usleep_ms(1);
    ctx->neurax->reg_config = NEURAX_FRAME_CONFIG(frame_height, frame_width);
    ctx->neurax->reg_conv_config_0 = (kernel << 24) | stride;
    ctx->neurax->reg_conv_config_1 = (output_channels << 8) | input_channels;
    ctx->neurax->reg_batch_size = 1;
    __sync_synchronize();

    ctx->neurax->reg_cmd = CMD_ENABLE | CMD_OP_CONV | CMD_START;
    __sync_synchronize();
    pause_us(10);
    ctx->neurax->reg_cmd = CMD_ENABLE | CMD_OP_CONV;

    deadline = now_us() + DMA_TIMEOUT_US;
    next_report = now_us() + 2000000u;
    do {
        status = ctx->neurax->reg_status;
        if (status & NEURAX_STATUS_ERROR) {
            fprintf(stderr, "[UIO tile] FPGA rejected Conv (STATUS=0x%08x)\n",
                    status);
            if (kernel <= frame_height && kernel <= frame_width && stride != 0) {
                const uint32_t frame_out =
                    (frame_height - kernel) / stride + 1u;
                const uint32_t frame_out_w =
                    (frame_width - kernel) / stride + 1u;
                const uint32_t layout_words =
                    frame_height * frame_width *
                        input_channels +
                    kernel * kernel * input_channels * output_channels +
                    output_channels + frame_out * frame_out_w * output_channels;
                fprintf(stderr,
                        "[UIO tile] Conv cfg: kernel=%u stride=%u in_ch=%u "
                        "out_ch=%u batch=%u frame=%ux%u cfg0=0x%08x "
                        "cfg1=0x%08x estimated RAM=%u/%u words\n",
                        kernel, stride, input_channels, output_channels,
                        ctx->neurax->reg_batch_size, frame_height, frame_width,
                        ctx->neurax->reg_conv_config_0,
                        ctx->neurax->reg_conv_config_1, layout_words,
                        NEURAX_FPGA_RAM_WORD_CAPACITY);
            }
            return -1;
        }
        if (status & STATUS_DONE) {
            if (fpga_cycles_out)
                *fpga_cycles_out = ctx->neurax->reg_debug_cycles;
            return 0;
        }
        if (now_us() >= next_report) {
            fprintf(stderr, "[UIO tile] waiting for Conv completion (STATUS=0x%08x)\n",
                    status);
            next_report = now_us() + 2000000u;
        }
        usleep_ms(1);
    } while (now_us() < deadline);

    fprintf(stderr, "[UIO tile] Conv timeout (STATUS=0x%08x)\n", status);
    return -1;
}

static int start_simple_operation(struct neurax_uio_ctx *ctx,
                                  uint32_t operation_select)
{
    volatile uint32_t status;
    uint64_t deadline;
    ctx->neurax->reg_cmd = 0;
    usleep_ms(1);
    ctx->neurax->reg_cmd = CMD_ENABLE;
    usleep_ms(1);
    ctx->neurax->reg_batch_size = 1;
    __sync_synchronize();
    ctx->neurax->reg_cmd = CMD_ENABLE | operation_select | CMD_START;
    __sync_synchronize();
    pause_us(10);
    ctx->neurax->reg_cmd = CMD_ENABLE | operation_select;

    deadline = now_us() + DMA_TIMEOUT_US;
    do {
        status = ctx->neurax->reg_status;
        if (status & NEURAX_STATUS_ERROR) {
            fprintf(stderr, "[UIO tile] FPGA rejected operation (STATUS=0x%08x)\n",
                    status);
            return -1;
        }
        if (status & STATUS_DONE)
            return 0;
        usleep_ms(1);
    } while (now_us() < deadline);
    fprintf(stderr, "[UIO tile] operation timeout (STATUS=0x%08x)\n", status);
    return -1;
}

static int upload_ram_image(struct neurax_uio_backend *backend,
                            const uint32_t *ram, uint32_t word_count)
{
    if (!ram || word_count == 0 || word_count > FPGA_RAM_WORDS)
        return -1;
    const size_t byte_count = (size_t)word_count * sizeof(*ram);
    return neurax_dma_write(&backend->ctx, ram, byte_count) ==
           (ssize_t)byte_count ? 0 : -1;
}

static int read_ram_words(struct neurax_uio_backend *backend,
                          uint32_t start_word, uint32_t word_count,
                          int32_t *destination)
{
    struct neurax_uio_ctx *ctx = &backend->ctx;
    const uint32_t chunk_words = MSGDMA_MAX_TRANSFER_BYTES / sizeof(uint32_t);
    uint32_t *rx_words = (uint32_t *)ctx->rx_buf;
    for (uint32_t offset = 0; offset < word_count; offset += chunk_words) {
        uint32_t count = word_count - offset;
        if (count > chunk_words)
            count = chunk_words;
        if (readback_ram_chunk(ctx, start_word + offset, count) < 0)
            return -1;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t raw = rx_words[start_word + offset + i];
            destination[offset + i] = (int32_t)encode_word(
                raw, backend->byte_swap_words);
        }
    }
    return 0;
}

void *neurax_uio_backend_open(int byte_swap_words)
{
    struct neurax_uio_backend *backend = calloc(1, sizeof(*backend));
    if (!backend)
        return NULL;
    if (neurax_uio_init(&backend->ctx) < 0) {
        free(backend);
        return NULL;
    }
    backend->byte_swap_words = byte_swap_words != 0;
    return backend;
}

void neurax_uio_backend_close(void *opaque)
{
    struct neurax_uio_backend *backend = opaque;
    if (!backend)
        return;
    if (backend->conv_tile_count != 0) {
        fprintf(stderr,
                "[UIO timing] Conv tiles=%zu pack=%.3fs upload=%.3fs "
                "compute=%.3fs readback=%.3fs total=%.3fs\n",
                backend->conv_tile_count,
                backend->pack_us / 1e6, backend->upload_us / 1e6,
                backend->compute_us / 1e6, backend->readback_us / 1e6,
                (backend->pack_us + backend->upload_us +
                 backend->compute_us + backend->readback_us) / 1e6);
        if (backend->fpga_cycle_samples == backend->conv_tile_count) {
            const double fpga_seconds = (double)backend->fpga_cycles /
                                        NEURAX_FPGA_CLOCK_HZ;
            fprintf(stderr,
                    "[UIO FPGA timing] cycles=%llu active=%.3fs "
                    "host_overhead=%.3fs samples=%zu/%zu\n",
                    (unsigned long long)backend->fpga_cycles, fpga_seconds,
                    backend->compute_us / 1e6 - fpga_seconds,
                    backend->fpga_cycle_samples, backend->conv_tile_count);
        } else {
            fprintf(stderr,
                    "[UIO FPGA timing] cycle counter unavailable for %zu/%zu "
                    "tiles; rebuild and program the FPGA bitstream\n",
                    backend->conv_tile_count - backend->fpga_cycle_samples,
                    backend->conv_tile_count);
        }
        fflush(stderr);
    }
    neurax_uio_deinit(&backend->ctx);
    free(backend);
}

int neurax_uio_backend_conv_tile(void *opaque,
                                 const neurax_conv_tile_t *tile,
                                 const float *input_nhwc,
                                 const float *weights_hwio,
                                 const float *bias,
                                 float *output_nhwc)
{
    struct neurax_uio_backend *backend = opaque;
    struct neurax_uio_ctx *ctx;
    struct neurax_ram_layout layout;
    uint32_t *ram = NULL;
    int32_t *quantized = NULL;
    size_t input_count, weight_count, output_count, total_q;
    size_t output_h, output_w;
    double input_max = 0.0, weight_max = 0.0, output_bound = 0.0;
    double input_scale, weight_scale, output_scale;
    uint64_t phase_start = 0;
    uint64_t tile_pack_us = 0, tile_upload_us = 0;
    uint64_t tile_compute_us = 0, tile_readback_us = 0;
    uint32_t tile_fpga_cycles = 0;
    ssize_t upload_result;
    int operation_result;
    int result = -1;

    if (!backend || !tile || !input_nhwc || !weights_hwio || !bias ||
        !output_nhwc || tile->tile_input_height == 0 ||
        tile->tile_input_height > NEURAX_FPGA_TILE_INPUT_HEIGHT ||
        tile->tile_input_width == 0 ||
        tile->tile_input_width > NEURAX_FPGA_TILE_INPUT_WIDTH ||
        tile->input_channel_count == 0 || tile->input_channel_count > 16 ||
        tile->output_channel_count == 0 || tile->output_channel_count > 16 ||
        tile->effective_kernel == 0 || tile->effective_kernel > 11 ||
        tile->stride == 0 || tile->stride > 4 ||
        tile->tile_input_height < tile->effective_kernel ||
        tile->tile_input_width < tile->effective_kernel ||
        tile->full_tile_output_height !=
            (tile->tile_input_height - tile->effective_kernel) / tile->stride + 1 ||
        tile->full_tile_output_width !=
            (tile->tile_input_width - tile->effective_kernel) / tile->stride + 1)
        return -1;
    ++backend->conv_tile_count;
    if (backend->conv_tile_count == 1 || backend->conv_tile_count % 8 == 0) {
        fprintf(stderr,
                "[UIO tile] Conv tile %zu: batch=%zu group=%zu output=(%zu,%zu) "
                "channels in=%zu+%zu out=%zu+%zu\n",
                backend->conv_tile_count, tile->batch_index, tile->group_index,
                tile->output_y, tile->output_x, tile->input_channel_start,
                tile->input_channel_count, tile->output_channel_start,
                tile->output_channel_count);
        fflush(stderr);
    }
    ctx = &backend->ctx;
    phase_start = now_us();

    if (neurax_layout_conv(&layout,
                           (uint32_t)tile->tile_input_height,
                           (uint32_t)tile->tile_input_width,
                           (uint32_t)tile->effective_kernel,
                           (uint32_t)tile->stride, 0,
                           (uint32_t)tile->input_channel_count,
                           (uint32_t)tile->output_channel_count, 1) < 0)
        return -1;

    output_h = tile->full_tile_output_height;
    output_w = tile->full_tile_output_width;
    if (checked_product4(tile->tile_input_height, tile->tile_input_width,
                         tile->input_channel_count, 1, &input_count) < 0 ||
        checked_product4(tile->effective_kernel, tile->effective_kernel,
                         tile->input_channel_count,
                         tile->output_channel_count, &weight_count) < 0 ||
        checked_product4(output_h, output_w, tile->output_channel_count, 1,
                         &output_count) < 0 ||
        checked_add_size(input_count, weight_count, &total_q) < 0 ||
        checked_add_size(total_q, tile->output_channel_count, &total_q) < 0 ||
        total_q > SIZE_MAX / sizeof(*quantized))
        return -1;

    ram = calloc(FPGA_RAM_WORDS, sizeof(*ram));
    quantized = malloc(total_q * sizeof(*quantized));
    if (!ram || !quantized)
        goto cleanup;

    for (size_t i = 0; i < input_count; ++i) {
        const double magnitude = fabs((double)input_nhwc[i]);
        if (!isfinite(magnitude))
            goto cleanup;
        if (magnitude > input_max)
            input_max = magnitude;
    }
    for (size_t i = 0; i < weight_count; ++i) {
        const double magnitude = fabs((double)weights_hwio[i]);
        if (!isfinite(magnitude))
            goto cleanup;
        if (magnitude > weight_max)
            weight_max = magnitude;
    }
    for (size_t oc = 0; oc < tile->output_channel_count; ++oc) {
        double weight_sum = 0.0;
        for (size_t ky = 0; ky < tile->effective_kernel; ++ky)
            for (size_t kx = 0; kx < tile->effective_kernel; ++kx)
                for (size_t ic = 0; ic < tile->input_channel_count; ++ic) {
                    const size_t wi =
                        (((ky * tile->effective_kernel + kx) *
                          tile->input_channel_count + ic) *
                         tile->output_channel_count + oc);
                    weight_sum += fabs((double)weights_hwio[wi]);
                }
        const double bound = input_max * weight_sum + fabs((double)bias[oc]);
        if (!isfinite(bound))
            goto cleanup;
        if (bound > output_bound)
            output_bound = bound;
    }
    if (neurax_hps_select_q24_8_scales(input_max, weight_max, output_bound,
                                      &input_scale, &weight_scale) < 0)
        goto cleanup;
    output_scale = input_scale * weight_scale;
    if (!(output_scale > 0.0) || !isfinite(output_scale))
        goto cleanup;

    for (size_t i = 0; i < input_count; ++i) {
        if (quantize_scaled(input_nhwc[i], input_scale, &quantized[i]) < 0)
            goto cleanup;
        ram[layout.input_base + i] = encode_word(
            (uint32_t)quantized[i], backend->byte_swap_words);
    }
    for (size_t i = 0; i < weight_count; ++i) {
        if (quantize_scaled(weights_hwio[i], weight_scale,
                            &quantized[input_count + i]) < 0)
            goto cleanup;
        ram[layout.weight_base + i] = encode_word(
            (uint32_t)quantized[input_count + i], backend->byte_swap_words);
    }
    for (size_t i = 0; i < tile->output_channel_count; ++i) {
        if (quantize_scaled(bias[i], output_scale,
                            &quantized[input_count + weight_count + i]) < 0)
            goto cleanup;
        ram[layout.bias_base + i] = encode_word(
            (uint32_t)quantized[input_count + weight_count + i],
            backend->byte_swap_words);
    }

    if (backend->conv_tile_count == 1 || backend->conv_tile_count % 8 == 0) {
        fprintf(stderr,
            "[UIO tile] uploading %u RAM words for tile %zu (frame=%zux%zu, channels=%zu/%zu)\n",
            layout.end_word, backend->conv_tile_count,
            tile->tile_input_height, tile->tile_input_width,
            tile->input_channel_count, tile->output_channel_count);
        fprintf(stderr,
            "[UIO tile] Q24.8 scales input=%.9g weight=%.9g output=%.9g bound=%.9g\n",
            input_scale, weight_scale, output_scale, output_bound);
        fflush(stderr);
    }
    tile_pack_us = now_us() - phase_start;
    backend->pack_us += tile_pack_us;

    phase_start = now_us();
    upload_result = neurax_dma_write(ctx, ram,
                                     (size_t)layout.end_word * sizeof(*ram));
    tile_upload_us = now_us() - phase_start;
    backend->upload_us += tile_upload_us;
    if (upload_result != (ssize_t)((size_t)layout.end_word * sizeof(*ram))) {
        fprintf(stderr, "[UIO tile] RAM upload failed on Conv tile %zu\n",
            backend->conv_tile_count);
        goto cleanup;
        }
    if (backend->conv_tile_count == 1 || backend->conv_tile_count % 8 == 0)
        fprintf(stderr, "[UIO tile] RAM upload complete; starting Conv tile %zu\n",
                backend->conv_tile_count);
    phase_start = now_us();
    operation_result = start_conv(ctx, (uint32_t)tile->effective_kernel,
                                  (uint32_t)tile->stride,
                                  (uint32_t)tile->input_channel_count,
                                  (uint32_t)tile->output_channel_count,
                                  (uint32_t)tile->tile_input_height,
                                  (uint32_t)tile->tile_input_width,
                                  &tile_fpga_cycles);
    tile_compute_us = now_us() - phase_start;
    backend->compute_us += tile_compute_us;
    backend->fpga_cycles += tile_fpga_cycles;
    if (tile_fpga_cycles != 0)
        ++backend->fpga_cycle_samples;
    if (operation_result < 0)
        goto cleanup;

    fprintf(stderr,
            "[UIO FPGA cycle] tile=%zu cycles=%u active=%.3fms\n",
            backend->conv_tile_count, tile_fpga_cycles,
            (double)tile_fpga_cycles * 1000.0 / NEURAX_FPGA_CLOCK_HZ);

    const uint32_t max_chunk_words = MSGDMA_MAX_TRANSFER_BYTES / sizeof(uint32_t);
    uint32_t *rx_words = (uint32_t *)ctx->rx_buf;
    phase_start = now_us();
    for (uint32_t offset = 0; offset < layout.output_words;
         offset += max_chunk_words) {
        uint32_t count = layout.output_words - offset;
        if (count > max_chunk_words)
            count = max_chunk_words;
        if (readback_ram_chunk(ctx, layout.output_base + offset, count) < 0) {
            tile_readback_us = now_us() - phase_start;
            backend->readback_us += tile_readback_us;
            goto cleanup;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t raw = rx_words[layout.output_base + offset + i];
            const int32_t fixed = (int32_t)encode_word(
                raw, backend->byte_swap_words);
            const size_t output_index = offset + i;
            output_nhwc[output_index] =
                (float)((double)fixed / (256.0 * output_scale));
        }
    }
    tile_readback_us = now_us() - phase_start;
    backend->readback_us += tile_readback_us;
    result = 0;

    if (backend->conv_tile_count == 1 || backend->conv_tile_count % 32 == 0) {
        fprintf(stderr,
                "[UIO timing] tile=%zu pack=%.2fms upload=%.2fms "
                "compute=%.2fms fpga_cycles=%u fpga=%.2fms "
                "readback=%.2fms\n",
                backend->conv_tile_count, tile_pack_us / 1000.0,
                tile_upload_us / 1000.0, tile_compute_us / 1000.0,
                tile_fpga_cycles,
                (double)tile_fpga_cycles * 1000.0 / NEURAX_FPGA_CLOCK_HZ,
                tile_readback_us / 1000.0);
        fflush(stderr);
    }

cleanup:
    free(quantized);
    free(ram);
    return result;
}

static int execute_relu(struct neurax_uio_backend *backend,
                        const neurax_node_t *node,
                        const neurax_tensor_t *tensors,
                        size_t tensor_count)
{
    const neurax_tensor_t *input, *output;
    /* Each FPGA activation pass needs input + output words in its 64K RAM. */
    const size_t max_chunk_words = FPGA_ACTIVATION_MAX_CHUNK_WORDS;
    uint32_t *ram = NULL;
    int32_t *fixed = NULL;
    int result = -1;

    if (node->input_count != 1 || node->input[0] >= tensor_count ||
        node->output >= tensor_count) {
        fprintf(stderr, "[UIO Relu] invalid graph indices (inputs=%zu output=%zu tensors=%zu)\n",
                node->input_count, node->output, tensor_count);
        return -1;
    }
    input = &tensors[node->input[0]];
    output = &tensors[node->output];
    if (!input->data || !output->data || input->count == 0 ||
        input->count != output->count || input->count > SIZE_MAX / sizeof(*fixed)) {
        fprintf(stderr,
                "[UIO Relu] invalid tensors (input=%zu output=%zu, data=%d/%d)\n",
                input->count, output->count, input->data != NULL,
                output->data != NULL);
        return -1;
    }
    if (input->rank != output->rank) {
        fprintf(stderr, "[UIO Relu] rank mismatch (%zu vs %zu)\n",
                input->rank, output->rank);
        return -1;
    }
    for (size_t i = 0; i < input->rank; ++i)
        if (input->dims[i] != output->dims[i]) {
            fprintf(stderr, "[UIO Relu] dimension %zu mismatch (%zu vs %zu)\n",
                    i, input->dims[i], output->dims[i]);
            return -1;
        }

    ram = calloc(FPGA_RAM_WORDS, sizeof(*ram));
    fixed = malloc(max_chunk_words * sizeof(*fixed));
    if (!ram || !fixed) {
        fprintf(stderr, "[UIO Relu] host allocation failed for %zu input values\n",
                input->count);
        goto cleanup;
    }
    fprintf(stderr, "[UIO Relu] processing %zu values in chunks of at most %zu\n",
            input->count, max_chunk_words);
    for (size_t offset = 0; offset < input->count; offset += max_chunk_words) {
        struct neurax_ram_layout layout;
        size_t count = input->count - offset;
        double input_scale = 1.0;
        if (count > max_chunk_words)
            count = max_chunk_words;
        if (neurax_layout_activation(&layout, (uint32_t)count) < 0) {
            fprintf(stderr,
                    "[UIO Relu] cannot fit activation chunk offset=%zu count=%zu in RAM\n",
                    offset, count);
            goto cleanup;
        }
        if (neurax_hps_quantize_q24_8_auto_scale(
                input->data + offset, fixed, count, &input_scale) < 0) {
            for (size_t i = 0; i < count; ++i) {
                if (!isfinite(input->data[offset + i])) {
                    fprintf(stderr,
                            "[UIO Relu] non-finite input at tensor[%zu]=%.9g\n",
                            offset + i, input->data[offset + i]);
                    break;
                }
            }
            goto cleanup;
        }
        if (input_scale != 1.0)
            fprintf(stderr,
                    "[UIO Relu] auto-scaled chunk offset=%zu count=%zu by %.9g for Q24.8\n",
                    offset, count, input_scale);
        memset(ram, 0, (size_t)layout.end_word * sizeof(*ram));
        for (size_t i = 0; i < count; ++i)
            ram[layout.input_base + i] = encode_word(
                (uint32_t)fixed[i], backend->byte_swap_words);
        if (upload_ram_image(backend, ram, layout.end_word) < 0) {
            fprintf(stderr,
                    "[UIO Relu] RAM upload failed at offset=%zu count=%zu words=%u\n",
                    offset, count, layout.end_word);
            goto cleanup;
        }
        backend->ctx.neurax->reg_activation_config = ((uint32_t)count << 8);
        backend->ctx.neurax->reg_activation_alpha = 0;
        if (start_simple_operation(&backend->ctx, UIO_CMD_OP_ACTIVATION) < 0) {
            fprintf(stderr,
                    "[UIO Relu] FPGA activation failed at offset=%zu count=%zu "
                    "cfg=0x%08x frame=0x%08x\n",
                    offset, count, backend->ctx.neurax->reg_activation_config,
                    backend->ctx.neurax->reg_config);
            goto cleanup;
        }
        if (read_ram_words(backend, layout.output_base, layout.output_words,
                           fixed) < 0) {
            fprintf(stderr,
                    "[UIO Relu] readback failed at offset=%zu count=%zu start=%u\n",
                    offset, count, layout.output_base);
            goto cleanup;
        }
        if (neurax_hps_dequantize_q24_8(fixed, output->data + offset, count) < 0) {
            fprintf(stderr,
                    "[UIO Relu] dequantization failed at offset=%zu count=%zu\n",
                    offset, count);
            goto cleanup;
        }
        if (input_scale != 1.0) {
            for (size_t i = 0; i < count; ++i) {
                const double restored =
                    (double)output->data[offset + i] / input_scale;
                if (!isfinite(restored) || restored > FLT_MAX ||
                    restored < -FLT_MAX) {
                    fprintf(stderr,
                            "[UIO Relu] rescaled output is not representable at tensor[%zu]\n",
                            offset + i);
                    goto cleanup;
                }
                output->data[offset + i] = (float)restored;
            }
        }
    }
    result = 0;

cleanup:
    free(fixed);
    free(ram);
    return result;
}

static int execute_maxpool(struct neurax_uio_backend *backend,
                           const neurax_node_t *node,
                           const neurax_tensor_t *tensors,
                           size_t tensor_count)
{
    const neurax_tensor_t *input, *output;
    const size_t window = node->attr.pool.window;
    const size_t stride = node->attr.pool.stride;
    size_t expected_h, expected_w, padded_h, padded_w, channel_chunk = 0;
    size_t frame_output_w;
    uint32_t *ram = NULL;
    int32_t *fixed = NULL;
    int result = -1;

    if (node->input_count != 1 || node->input[0] >= tensor_count ||
        node->output >= tensor_count || node->attr.pool.dilation != 1 ||
        node->attr.pool.ceil_mode)
        return -1;
    input = &tensors[node->input[0]];
    output = &tensors[node->output];
    if (!input->data || !output->data || input->rank != 4 || output->rank != 4 ||
        input->dims[0] == 0 || input->dims[1] == 0 ||
        input->dims[2] == 0 || input->dims[2] > NEURAX_FPGA_TILE_INPUT_HEIGHT ||
        input->dims[3] == 0 || input->dims[3] > NEURAX_FPGA_TILE_INPUT_WIDTH ||
        window == 0 || window > 8 || stride == 0 || stride > 8 ||
        node->attr.pool.pad_top >= window ||
        node->attr.pool.pad_bottom >= window ||
        node->attr.pool.pad_left >= window ||
        node->attr.pool.pad_right >= window ||
        checked_add_size(input->dims[2], node->attr.pool.pad_top, &padded_h) < 0 ||
        checked_add_size(padded_h, node->attr.pool.pad_bottom, &padded_h) < 0 ||
        checked_add_size(input->dims[3], node->attr.pool.pad_left, &padded_w) < 0 ||
        checked_add_size(padded_w, node->attr.pool.pad_right, &padded_w) < 0 ||
        padded_h > NEURAX_FPGA_TILE_INPUT_HEIGHT ||
        padded_w > NEURAX_FPGA_TILE_INPUT_WIDTH ||
        window > padded_h || window > padded_w)
        return -1;
    expected_h = (padded_h - window) / stride + 1;
    expected_w = (padded_w - window) / stride + 1;
    if (output->dims[0] != input->dims[0] ||
        output->dims[1] != input->dims[1] ||
        output->dims[2] != expected_h || output->dims[3] != expected_w)
        return -1;

    for (size_t channels = input->dims[1] < 16 ? input->dims[1] : 16;
         channels > 0; --channels) {
        struct neurax_ram_layout candidate;
        if (neurax_layout_pool(&candidate, (uint32_t)padded_h,
                               (uint32_t)padded_w,
                               (uint32_t)window, (uint32_t)stride,
                               (uint32_t)channels, 1) == 0) {
            channel_chunk = channels;
            break;
        }
    }
    if (channel_chunk == 0)
        return -1;
    frame_output_w = (padded_w - window) / stride + 1;

    ram = calloc(FPGA_RAM_WORDS, sizeof(*ram));
    fixed = malloc((size_t)(((padded_h - window) / stride + 1) *
                            frame_output_w * channel_chunk) *
                   sizeof(*fixed));
    if (!ram || !fixed)
        goto cleanup;

    for (size_t n = 0; n < input->dims[0]; ++n) {
        for (size_t channel_start = 0; channel_start < input->dims[1];
             channel_start += channel_chunk) {
            const size_t channels = input->dims[1] - channel_start < channel_chunk
                                  ? input->dims[1] - channel_start : channel_chunk;
            struct neurax_ram_layout layout;
            if (neurax_layout_pool(&layout, (uint32_t)padded_h,
                                   (uint32_t)padded_w,
                                   (uint32_t)window, (uint32_t)stride,
                                   (uint32_t)channels, 1) < 0)
                goto cleanup;
            memset(ram, 0, (size_t)layout.end_word * sizeof(*ram));
            for (size_t y = 0; y < padded_h; ++y) {
                for (size_t x = 0; x < padded_w; ++x) {
                    for (size_t c = 0; c < channels; ++c) {
                        const size_t dst =
                            (y * padded_w + x) * channels + c;
                        int32_t value = INT32_MIN;
                        if (y >= node->attr.pool.pad_top &&
                            y - node->attr.pool.pad_top < input->dims[2] &&
                            x >= node->attr.pool.pad_left &&
                            x - node->attr.pool.pad_left < input->dims[3]) {
                            const size_t src =
                                ((n * input->dims[1] + channel_start + c) *
                                 input->dims[2] + y - node->attr.pool.pad_top) *
                                input->dims[3] + x - node->attr.pool.pad_left;
                            if (quantize_one(input->data[src], &value) < 0)
                                goto cleanup;
                        }
                        ram[layout.input_base + dst] = encode_word(
                            (uint32_t)value, backend->byte_swap_words);
                    }
                }
            }
            if (upload_ram_image(backend, ram, layout.end_word) < 0)
                goto cleanup;
            backend->ctx.neurax->reg_config =
                NEURAX_FRAME_CONFIG((uint32_t)padded_h, (uint32_t)padded_w);
            backend->ctx.neurax->reg_pool_config =
                ((uint32_t)channels << 24) | ((uint32_t)stride << 8) |
                (uint32_t)window; /* MAX pool, no padding */
            if (start_simple_operation(&backend->ctx, UIO_CMD_OP_POOLING) < 0 ||
                read_ram_words(backend, layout.output_base,
                               layout.output_words, fixed) < 0)
                goto cleanup;

            for (size_t y = 0; y < expected_h; ++y) {
                for (size_t x = 0; x < expected_w; ++x) {
                    for (size_t c = 0; c < channels; ++c) {
                        const size_t src =
                            (y * frame_output_w + x) * channels + c;
                        const size_t dst =
                            ((n * input->dims[1] + channel_start + c) *
                             expected_h + y) * expected_w + x;
                        output->data[dst] = (float)fixed[src] / 256.0f;
                    }
                }
            }
        }
    }
    result = 0;

cleanup:
    free(fixed);
    free(ram);
    return result;
}

int neurax_uio_backend_execute(void *opaque,
                               const neurax_node_t *node,
                               const neurax_tensor_t *tensors,
                               size_t tensor_count)
{
    struct neurax_uio_backend *backend = opaque;
    if (!backend || !node || !tensors)
        return -1;
    switch (node->op) {
    case NEURAX_OP_FPGA_RELU:
        return execute_relu(backend, node, tensors, tensor_count);
    case NEURAX_OP_FPGA_MAXPOOL:
        return execute_maxpool(backend, node, tensors, tensor_count);
    default:
        return -1;
    }
}
