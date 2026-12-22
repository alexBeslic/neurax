#define _POSIX_C_SOURCE 200809L
#include "neurax_uio_user.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#define UIO_DEVICE_NAME "neurax-msgdma"
#define UIO_READ_ARM_TIMEOUT_US 100000u

/** Read CLOCK_MONOTONIC in microseconds for bounded DMA polling loops. */
static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static void sleep_ms(unsigned int milliseconds)
{
    struct timespec delay = {
        .tv_sec = milliseconds / 1000u,
        .tv_nsec = (long)(milliseconds % 1000u) * 1000000L
    };
    nanosleep(&delay, NULL);
}

/**
 * Find the UIO node by its kernel-reported name rather than assuming uio0.
 * @return Numeric UIO index, or -1 if the device is not present.
 */
static int find_uio_by_name(const char *target)
{
    DIR *directory = opendir("/sys/class/uio");
    if (!directory) {
        perror("opendir /sys/class/uio");
        return -1;
    }

    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (strncmp(entry->d_name, "uio", 3) != 0)
            continue;

        char path[512];
        snprintf(path, sizeof(path), "/sys/class/uio/%s/name", entry->d_name);
        FILE *file = fopen(path, "r");
        if (!file)
            continue;

        char name[64] = {0};
        if (fgets(name, sizeof(name), file)) {
            size_t length = strlen(name);
            while (length > 0 && isspace((unsigned char)name[length - 1]))
                name[--length] = '\0';
            if (strcmp(name, target) == 0) {
                fclose(file);
                closedir(directory);
                return atoi(entry->d_name + 3);
            }
        }
        fclose(file);
    }

    closedir(directory);
    fprintf(stderr, "UIO device '%s' not found in /sys/class/uio\n", target);
    return -1;
}

static uintptr_t read_map_phys(int uio_index, int map_index)
{
    char path[256];
    snprintf(path, sizeof(path), "/sys/class/uio/uio%d/maps/map%d/addr",
             uio_index, map_index);
    FILE *file = fopen(path, "r");
    if (!file) {
        fprintf(stderr, "cannot open %s: %s\n", path, strerror(errno));
        return 0;
    }

    uintptr_t address = 0;
    if (fscanf(file, "%" SCNxPTR, &address) != 1) {
        fprintf(stderr, "failed to parse address from %s\n", path);
        fclose(file);
        return 0;
    }
    fclose(file);
    return address;
}

/**
 * Map the lightweight bridge. Both this path and full DMA initialization use
 * the same base mapping; bridge-only callers deliberately leave fd_uio closed.
 */
int neurax_uio_open_bridge(neurax_uio_ctx_t *ctx)
{
    if (!ctx)
        return -1;

    memset(ctx, 0, sizeof(*ctx));
    ctx->fd_mem = -1;
    ctx->fd_uio = -1;
    ctx->lw_base = MAP_FAILED;
    ctx->tx_buf = MAP_FAILED;
    ctx->rx_buf = MAP_FAILED;

    ctx->fd_mem = open("/dev/mem", O_RDWR | O_SYNC);
    if (ctx->fd_mem < 0) {
        perror("open /dev/mem");
        goto error;
    }

    ctx->lw_base = mmap(NULL, LW_BRIDGE_SPAN, PROT_READ | PROT_WRITE,
                        MAP_SHARED, ctx->fd_mem, LW_BRIDGE_BASE);
    if (ctx->lw_base == MAP_FAILED) {
        perror("mmap LW bridge");
        goto error;
    }

    ctx->m2s = (volatile struct msgdma_reg *)
        ((char *)ctx->lw_base + MSGDMA0_OFFSET);
    ctx->s2m = (volatile struct msgdma_reg *)
        ((char *)ctx->lw_base + MSGDMA1_OFFSET);

    return 0;

error:
    neurax_uio_deinit(ctx);
    return -1;
}

int neurax_uio_init(neurax_uio_ctx_t *ctx)
{
    if (!ctx || neurax_uio_open_bridge(ctx) < 0)
        return -1;

    /* Resolve the UIO node dynamically because Linux may assign another index. */
    const int uio_index = find_uio_by_name(UIO_DEVICE_NAME);
    if (uio_index < 0)
        goto error;

    char device_path[32];
    snprintf(device_path, sizeof(device_path), "/dev/uio%d", uio_index);
    ctx->fd_uio = open(device_path, O_RDWR | O_SYNC);
    if (ctx->fd_uio < 0) {
        fprintf(stderr, "open %s: %s\n", device_path, strerror(errno));
        goto error;
    }

    const long page_size = sysconf(_SC_PAGE_SIZE);
    if (page_size <= 0) {
        fprintf(stderr, "invalid system page size\n");
        goto error;
    }

    /* UIO map 0 is TX; map 1 is RX and begins at the next page offset. */
    ctx->tx_buf = mmap(NULL, DMA_BUF_SIZE, PROT_READ | PROT_WRITE,
                       MAP_SHARED, ctx->fd_uio, 0);
    if (ctx->tx_buf == MAP_FAILED) {
        perror("mmap UIO TX buffer");
        goto error;
    }
    ctx->rx_buf = mmap(NULL, DMA_BUF_SIZE, PROT_READ | PROT_WRITE,
                       MAP_SHARED, ctx->fd_uio, (off_t)page_size);
    if (ctx->rx_buf == MAP_FAILED) {
        perror("mmap UIO RX buffer");
        goto error;
    }

    ctx->tx_phys = read_map_phys(uio_index, 0);
    ctx->rx_phys = read_map_phys(uio_index, 1);
    if (!ctx->tx_phys || !ctx->rx_phys) {
        fprintf(stderr, "failed to read DMA addresses from sysfs\n");
        goto error;
    }

    /* Start from known CSR state before any descriptors are submitted. */
    if (msgdma_reset(ctx->m2s) < 0 || msgdma_reset(ctx->s2m) < 0) {
        fprintf(stderr, "mSGDMA did not leave RESETTING state\n");
        goto error;
    }
    return 0;

error:
    neurax_uio_deinit(ctx);
    return -1;
}

void neurax_uio_deinit(neurax_uio_ctx_t *ctx)
{
    if (!ctx)
        return;
    if (ctx->rx_buf && ctx->rx_buf != MAP_FAILED)
        munmap(ctx->rx_buf, DMA_BUF_SIZE);
    if (ctx->tx_buf && ctx->tx_buf != MAP_FAILED)
        munmap(ctx->tx_buf, DMA_BUF_SIZE);
    if (ctx->lw_base && ctx->lw_base != MAP_FAILED)
        munmap(ctx->lw_base, LW_BRIDGE_SPAN);
    if (ctx->fd_uio >= 0)
        close(ctx->fd_uio);
    if (ctx->fd_mem >= 0)
        close(ctx->fd_mem);
    memset(ctx, 0, sizeof(*ctx));
    ctx->fd_mem = -1;
    ctx->fd_uio = -1;
    ctx->lw_base = MAP_FAILED;
    ctx->tx_buf = MAP_FAILED;
    ctx->rx_buf = MAP_FAILED;
}

/** Validate a byte range before exposing an MMIO pointer to the BSP. */
volatile void *neurax_uio_mmio(neurax_uio_ctx_t *ctx, uint32_t offset,
                               size_t length)
{
    if (!ctx || !ctx->lw_base || ctx->lw_base == MAP_FAILED ||
        length == 0 || offset > LW_BRIDGE_SPAN ||
        length > LW_BRIDGE_SPAN - offset)
        return NULL;
    return (volatile void *)((char *)ctx->lw_base + offset);
}

ssize_t neurax_uio_dma_write(neurax_uio_ctx_t *ctx,
                             const void *src, size_t length)
{
    if (!ctx || !src || !ctx->tx_buf || ctx->tx_buf == MAP_FAILED ||
        length == 0 || length > DMA_BUF_SIZE) {
        fprintf(stderr, "[UIO DMA write] invalid buffer or length %zu\n", length);
        return -1;
    }

    /* mSGDMA descriptors are word-oriented; zero-pad only the final partial word. */
    const size_t padded_length = (length + 3u) & ~(size_t)3u;
    const size_t descriptor_count =
        (padded_length + MSGDMA_MAX_TRANSFER_BYTES - 1u) /
        MSGDMA_MAX_TRANSFER_BYTES;
    if (descriptor_count > MSGDMA_DESCRIPTOR_FIFO_DEPTH ||
        ctx->tx_phys > UINT32_MAX ||
        padded_length - 1u > (size_t)(UINT32_MAX - ctx->tx_phys)) {
        fprintf(stderr, "[UIO DMA write] transfer exceeds address/FIFO limits\n");
        return -1;
    }

    /* Copy into coherent memory, then publish it before descriptor GO writes. */
    memcpy(ctx->tx_buf, src, length);
    if (padded_length > length)
        memset((uint8_t *)ctx->tx_buf + length, 0, padded_length - length);
    __sync_synchronize();

    for (size_t offset = 0; offset < padded_length;) {
        size_t chunk_length = padded_length - offset;
        if (chunk_length > MSGDMA_MAX_TRANSFER_BYTES)
            chunk_length = MSGDMA_MAX_TRANSFER_BYTES;
        msgdma_push_descr(ctx->m2s, (uint32_t)(ctx->tx_phys + offset), 0,
                          (uint32_t)chunk_length, 0);
        offset += chunk_length;
    }

    uint32_t status = 0;
    uint32_t fill = 0;
    const uint64_t deadline = now_us() + DMA_TIMEOUT_US;
    do {
        status = ctx->m2s->csr_status;
        fill = ctx->m2s->csr_fill_lvl;
        if (status & (CSR_ST_STOPPED_ON_ERR | CSR_ST_STOPPED_EOP)) {
            fprintf(stderr,
                    "[UIO DMA write] stopped: CSR=0x%08x fill=0x%08x resp=%u\n",
                    status, fill, ctx->m2s->csr_resp_fill);
            msgdma_reset(ctx->m2s);
            return -1;
        }
        if (!(status & CSR_ST_BUSY) && (fill >> 16) == 0)
            return (ssize_t)length;
        sleep_ms(1);
    } while (now_us() < deadline);

    fprintf(stderr,
            "[UIO DMA write] timeout: descriptors=%zu CSR=0x%08x "
            "fill=0x%08x resp=%u\n",
            descriptor_count, status, fill, ctx->m2s->csr_resp_fill);
    msgdma_reset(ctx->m2s);
    return -1;
}

int neurax_uio_dma_read_arm(neurax_uio_ctx_t *ctx,
                            size_t rx_offset, size_t length)
{
    if (!ctx || !ctx->s2m || !ctx->rx_buf || ctx->rx_buf == MAP_FAILED ||
        length == 0 || length > MSGDMA_MAX_TRANSFER_BYTES ||
        (rx_offset & 3u) != 0 || (length & 3u) != 0 ||
        rx_offset > DMA_BUF_SIZE || length > DMA_BUF_SIZE - rx_offset ||
        ctx->rx_phys > UINT32_MAX ||
        rx_offset > (size_t)(UINT32_MAX - ctx->rx_phys) ||
        length - 1u > (size_t)(UINT32_MAX - ctx->rx_phys - rx_offset)) {
        fprintf(stderr, "[UIO DMA read] invalid destination range/length\n");
        return -1;
    }

    /* Queue destination first; the BSP starts the FPGA stream separately. */
    msgdma_push_descr(ctx->s2m, 0,
                      (uint32_t)(ctx->rx_phys + rx_offset),
                      (uint32_t)length, 0);

    uint32_t status = 0;
    uint32_t fill = 0;
    const uint64_t deadline = now_us() + UIO_READ_ARM_TIMEOUT_US;
    do {
        status = ctx->s2m->csr_status;
        fill = ctx->s2m->csr_fill_lvl;
        if ((status & CSR_ST_BUSY) || (fill >> 16) != 0)
            return 0;
        sleep_ms(1);
    } while (now_us() < deadline);

    fprintf(stderr,
            "[UIO DMA read] descriptor not accepted: CSR=0x%08x "
            "fill=0x%08x resp=%u\n",
            status, fill, ctx->s2m->csr_resp_fill);
    return -1;
}

int neurax_uio_dma_read_status(neurax_uio_ctx_t *ctx,
                               uint32_t *status, uint32_t *fill_level,
                               uint32_t *response_fill)
{
    if (!ctx || !ctx->s2m)
        return -1;
    if (status)
        *status = ctx->s2m->csr_status;
    if (fill_level)
        *fill_level = ctx->s2m->csr_fill_lvl;
    if (response_fill)
        *response_fill = ctx->s2m->csr_resp_fill;
    return 0;
}

void *neurax_uio_rx_buffer(neurax_uio_ctx_t *ctx)
{
    return ctx && ctx->rx_buf != MAP_FAILED ? ctx->rx_buf : NULL;
}
