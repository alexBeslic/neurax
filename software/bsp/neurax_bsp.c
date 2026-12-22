/**
 * @file neurax_bsp.c
 * @brief Neurax FPGA CNN Accelerator - BSP Implementation
 */

#define _POSIX_C_SOURCE 200809L
#include "neurax_bsp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WRITE_RESET_TIMEOUT_US 200000u
#define DEFAULT_OPERATION_TIMEOUT_US 50000000u
#define READ_DESCRIPTOR_ARM_TIMEOUT_US 100000u

/** Monotonic wall-clock source used for hardware timeout deadlines. */
static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static void sleep_us(uint32_t microseconds)
{
    struct timespec delay = {
        .tv_sec = microseconds / 1000000u,
        .tv_nsec = (long)(microseconds % 1000000u) * 1000L
    };
    nanosleep(&delay, NULL);
}

static int valid_bsp(const neurax_bsp_t *bsp)
{
    return bsp && bsp->regs;
}

/** Acquire full UIO/DMA resources, then bind the Neurax register window. */
int neurax_bsp_init(neurax_bsp_t *bsp)
{
    if (!bsp)
        return -1;
    memset(bsp, 0, sizeof(*bsp));
    if (neurax_uio_init(&bsp->transport) < 0)
        return -1;
    bsp->regs = (volatile uint32_t *)neurax_uio_mmio(
        &bsp->transport, NEURAX_REG_OFFSET, NEURAX_REG_SPAN);
    if (!bsp->regs) {
        fprintf(stderr, "BSP could not map Neurax registers\n");
        neurax_uio_deinit(&bsp->transport);
        return -1;
    }
    return 0;
}

void neurax_bsp_deinit(neurax_bsp_t *bsp)
{
    if (!bsp)
        return;
    if (bsp->regs)
        bsp->regs[REG_CMD] = 0;
    neurax_uio_deinit(&bsp->transport);
    memset(bsp, 0, sizeof(*bsp));
}

int neurax_bsp_read_magic_id(uint32_t *id)
{
    if (!id)
        return -1;

    /* A diagnostic ID read must not reset live DMA engines as full init does. */
    neurax_uio_ctx_t bridge;
    if (neurax_uio_open_bridge(&bridge) < 0)
        return -1;
    volatile uint32_t *registers = (volatile uint32_t *)neurax_uio_mmio(
        &bridge, NEURAX_REG_OFFSET, NEURAX_REG_SPAN);
    if (!registers) {
        neurax_uio_deinit(&bridge);
        return -1;
    }
    *id = registers[REG_READ_ONLY];
    __sync_synchronize();
    neurax_uio_deinit(&bridge);
    return 0;
}

uint32_t neurax_reg_read(neurax_bsp_t *bsp, int reg)
{
    if (!valid_bsp(bsp) || reg < 0 || reg >= (int)NEURAX_REG_COUNT)
        return UINT32_MAX;
    return bsp->regs[reg];
}

void neurax_reg_write(neurax_bsp_t *bsp, int reg, uint32_t value)
{
    if (!valid_bsp(bsp) || reg < 0 || reg >= (int)NEURAX_REG_COUNT)
        return;
    bsp->regs[reg] = value;
    __sync_synchronize();
}

int neurax_check_id(neurax_bsp_t *bsp)
{
    const uint32_t id = neurax_reg_read(bsp, REG_READ_ONLY);
    if (id != NEURAX_MAGIC_ID) {
        fprintf(stderr, "Neurax ID mismatch: expected 0x%08x, got 0x%08x\n",
                NEURAX_MAGIC_ID, id);
        return -1;
    }
    return 0;
}

int neurax_bsp_prepare(neurax_bsp_t *bsp)
{
    if (!valid_bsp(bsp))
        return -1;
    /* Re-arm edge-detected control logic: disable, wait, enable, and settle. */
    neurax_reg_write(bsp, REG_CMD, 0);
    // sleep_us(1000);
    neurax_reg_write(bsp, REG_CMD, CMD_ENABLE);
    // sleep_us(1000);
    return 0;
}

int neurax_set_frame_size(neurax_bsp_t *bsp, uint32_t height, uint32_t width)
{
    if (!valid_bsp(bsp) || height == 0 || width == 0 ||
        height > 0xFFFFu || width > 0xFFFFu)
        return -1;
    neurax_reg_write(bsp, REG_CONFIG, neurax_frame_config(height, width));
    return 0;
}

int neurax_config_conv(neurax_bsp_t *bsp, const neurax_conv_config_t *cfg)
{
    if (!valid_bsp(bsp) || !cfg || cfg->kernel_size == 0 ||
        cfg->kernel_size > 255 || cfg->stride == 0 || cfg->stride > 255 ||
        cfg->padding > 255 || cfg->input_channels == 0 ||
        cfg->input_channels > 16 || cfg->output_channels == 0 ||
        cfg->output_channels > 16)
        return -1;

    /* CONFIG_0: kernel[31:24], padding[15:8], stride[7:0].
     * CONFIG_1: output channels[15:8], input channels[7:0]. */
    neurax_reg_write(bsp, REG_CONV_CONFIG_0,
        (cfg->kernel_size << 24) | (cfg->padding << 8) | cfg->stride);
    neurax_reg_write(bsp, REG_CONV_CONFIG_1,
        (cfg->output_channels << 8) | cfg->input_channels);
    return 0;
}

int neurax_config_pool(neurax_bsp_t *bsp, const neurax_pool_config_t *cfg)
{
    if (!valid_bsp(bsp) || !cfg || cfg->pool_size == 0 ||
        cfg->pool_size > 255 || cfg->stride == 0 || cfg->stride > 255 ||
        cfg->pool_type > POOL_SUM || cfg->channels == 0 || cfg->channels > 16)
        return -1;
    neurax_reg_write(bsp, REG_POOL_CONFIG,
        (cfg->channels << 24) | (cfg->pool_type << 16) |
        (cfg->stride << 8) | cfg->pool_size);
    return 0;
}

int neurax_config_activation(neurax_bsp_t *bsp,
                             const neurax_activation_config_t *cfg)
{
    if (!valid_bsp(bsp) || !cfg || cfg->activation_type > ACT_ELU ||
        cfg->tensor_size == 0 || cfg->tensor_size > 0xFFFFu)
        return -1;
    neurax_reg_write(bsp, REG_ACTIVATION_CONFIG,
        (cfg->tensor_size << 8) | cfg->activation_type);
    neurax_reg_write(bsp, REG_ACTIVATION_ALPHA, (uint32_t)cfg->alpha);
    return 0;
}

int neurax_set_batch_size(neurax_bsp_t *bsp, uint32_t batch_size)
{
    if (!valid_bsp(bsp) || batch_size == 0 || batch_size > 255)
        return -1;
    neurax_reg_write(bsp, REG_BATCH_SIZE, batch_size);
    return 0;
}

int neurax_start(neurax_bsp_t *bsp, uint32_t operation)
{
    if (!valid_bsp(bsp) || operation > OP_ACTIVATION)
        return -1;
    const uint32_t operation_bits = operation << CMD_OP_SELECT_SHIFT;
    /* START is edge-detected in RTL, so assert briefly and explicitly clear it. */
    neurax_reg_write(bsp, REG_CMD, CMD_ENABLE | operation_bits | CMD_START);
    sleep_us(10);
    neurax_reg_write(bsp, REG_CMD, CMD_ENABLE | operation_bits);
    return 0;
}

int neurax_wait_done_timeout(neurax_bsp_t *bsp, uint32_t timeout_us,
                             uint32_t *final_status, uint32_t *fpga_cycles)
{
    if (!valid_bsp(bsp) || timeout_us == 0)
        return -1;

    const uint64_t deadline = now_us() + timeout_us;
    uint32_t status = 0;
    do {
        status = neurax_reg_read(bsp, REG_STATUS);
        if (status & NEURAX_STATUS_ERROR) {
            fprintf(stderr, "Neurax operation rejected (STATUS=0x%08x)\n", status);
            if (final_status)
                *final_status = status;
            return -1;
        }
        if (status & STATUS_DONE) {
            if (final_status)
                *final_status = status;
            if (fpga_cycles)
                *fpga_cycles = neurax_reg_read(bsp, REG_DEBUG_CYCLES);
            return 0;
        }
        sleep_us(1000);
    } while (now_us() < deadline);

    status = neurax_reg_read(bsp, REG_STATUS);
    if (final_status)
        *final_status = status;
    fprintf(stderr, "Neurax operation timed out (STATUS=0x%08x)\n", status);
    return -1;
}

int neurax_wait_done(neurax_bsp_t *bsp)
{
    return neurax_wait_done_timeout(bsp, DEFAULT_OPERATION_TIMEOUT_US, NULL, NULL);
}

int neurax_is_busy(neurax_bsp_t *bsp)
{
    return (neurax_reg_read(bsp, REG_STATUS) & STATUS_BUSY) != 0;
}

int neurax_is_done(neurax_bsp_t *bsp)
{
    return (neurax_reg_read(bsp, REG_STATUS) & STATUS_DONE) != 0;
}

static int reset_write_pointer(neurax_bsp_t *bsp)
{
    /* DATA_SC reset handshake places the next m2s payload at FPGA RAM word 0. */
    neurax_reg_write(bsp, REG_DATA_SC, NEURAX_DATA_SC_WR_RESET_REQ);
    const uint64_t deadline = now_us() + WRITE_RESET_TIMEOUT_US;
    uint32_t status;
    do {
        status = neurax_reg_read(bsp, REG_DATA_SC);
        if (status & NEURAX_DATA_SC_WR_RESET_ACK)
            return 0;
        sleep_us(1000);
    } while (now_us() < deadline);

    fprintf(stderr, "FPGA did not acknowledge RAM pointer reset (DATA_SC=0x%08x)\n",
            status);
    return -1;
}

int neurax_ram_write_words(neurax_bsp_t *bsp, const uint32_t *words,
                           uint32_t word_count)
{
    if (!valid_bsp(bsp) || !words || word_count == 0 ||
        word_count > FPGA_RAM_WORDS ||
        (uint64_t)word_count * sizeof(*words) > DMA_BUF_SIZE) {
        fprintf(stderr, "Invalid RAM write range/count (%u words)\n", word_count);
        return -1;
    }
    /* Keep RAM semantics here; raw memory copy and descriptors remain in UIO. */
    if (reset_write_pointer(bsp) < 0)
        return -1;

    const size_t byte_count = (size_t)word_count * sizeof(*words);
    return neurax_uio_dma_write(&bsp->transport, words, byte_count) ==
           (ssize_t)byte_count ? 0 : -1;
}

static int read_ram_chunk(neurax_bsp_t *bsp, uint32_t start_word,
                          uint32_t word_count)
{
    const uint32_t max_chunk_words =
        MSGDMA_MAX_TRANSFER_BYTES / (uint32_t)sizeof(uint32_t);
    if (word_count == 0 || word_count > max_chunk_words ||
        start_word >= FPGA_RAM_WORDS || word_count > FPGA_RAM_WORDS - start_word)
        return -1;

    uint32_t read_command;
    if (neurax_data_read_pack(start_word, word_count, &read_command) < 0)
        return -1;

    /* Prepare matching FPGA and DMA ranges before asserting READ_START. */
    const size_t byte_offset = (size_t)start_word * sizeof(uint32_t);
    const size_t byte_count = (size_t)word_count * sizeof(uint32_t);
    /* Clear stale control bits, program address/count, and arm the receiver first. */
    neurax_reg_write(bsp, REG_DATA_SC, 0);
    neurax_reg_write(bsp, REG_DATA_READ, read_command);
    if (neurax_uio_dma_read_arm(&bsp->transport, byte_offset, byte_count) < 0)
        return -1;

    /* Only now request FPGA streaming; both sides must complete this same chunk. */
    neurax_reg_write(bsp, REG_DATA_SC, NEURAX_DATA_SC_READ_START);
    const uint64_t deadline = now_us() + DMA_TIMEOUT_US;
    uint32_t dma_status = 0;
    uint32_t dma_fill = 0;
    uint32_t dma_response = 0;
    uint32_t data_status = 0;
    do {
        data_status = neurax_reg_read(bsp, REG_DATA_SC);
        if (data_status & NEURAX_DATA_SC_READ_ERROR) {
            fprintf(stderr, "FPGA rejected RAM read (DATA_SC=0x%08x)\n",
                    data_status);
            return -1;
        }
        if (neurax_uio_dma_read_status(&bsp->transport, &dma_status,
                                       &dma_fill, &dma_response) < 0)
            return -1;
        if (dma_status & (CSR_ST_STOPPED_ON_ERR | CSR_ST_STOPPED_EOP)) {
            fprintf(stderr,
                    "mSGDMA read stopped: CSR=0x%08x fill=0x%08x resp=0x%08x\n",
                    dma_status, dma_fill, dma_response);
            return -1;
        }
        /* Completion requires FPGA idle AND DMA idle with no queued descriptor. */
        if (!(dma_status & CSR_ST_BUSY) &&
            !(data_status & NEURAX_DATA_SC_BUSY) && (dma_fill >> 16) == 0) {
            __sync_synchronize();
            return 0;
        }
        sleep_us(1000);
    } while (now_us() < deadline);

    fprintf(stderr,
            "RAM read timed out at word %u (%u words): DATA_SC=0x%08x "
            "CSR=0x%08x fill=0x%08x resp=0x%08x\n",
            start_word, word_count, data_status, dma_status, dma_fill,
            dma_response);
    return -1;
}

int neurax_ram_read_words(neurax_bsp_t *bsp, uint32_t start_word,
                          uint32_t word_count, uint32_t *destination)
{
    if (!valid_bsp(bsp) || !destination || word_count == 0 ||
        start_word >= FPGA_RAM_WORDS ||
        word_count > FPGA_RAM_WORDS - start_word) {
        fprintf(stderr, "Invalid RAM read range start=%u count=%u\n",
                start_word, word_count);
        return -1;
    }

    uint32_t *rx_words = neurax_uio_rx_buffer(&bsp->transport);
    if (!rx_words)
        return -1;
    /* Keep each descriptor at or below Qsys's configured MAX_BYTE limit. */
    const uint32_t max_chunk_words =
        MSGDMA_MAX_TRANSFER_BYTES / (uint32_t)sizeof(uint32_t);
    for (uint32_t offset = 0; offset < word_count;) {
        uint32_t count = word_count - offset;
        if (count > max_chunk_words)
            count = max_chunk_words;
        if (read_ram_chunk(bsp, start_word + offset, count) < 0)
            return -1;
        memcpy(destination + offset, rx_words + start_word + offset,
               (size_t)count * sizeof(*destination));
        offset += count;
    }
    return 0;
}

uint32_t neurax_bsp_byte_swap32(uint32_t value)
{
    return ((value & 0x000000FFu) << 24) |
           ((value & 0x0000FF00u) << 8) |
           ((value & 0x00FF0000u) >> 8) |
           ((value & 0xFF000000u) >> 24);
}
