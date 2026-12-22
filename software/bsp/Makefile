# Build the BSP library and small board-level diagnostics with the ARM toolchain.
TOOLCHAIN_DIR := $(realpath ../../toolchain/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf)
CROSS_COMPILE ?= $(TOOLCHAIN_DIR)/bin/arm-none-linux-gnueabihf-
CC := $(CROSS_COMPILE)gcc
AR := $(CROSS_COMPILE)ar
STRIP := $(CROSS_COMPILE)strip
CFLAGS ?= -O2 -Wall -Wextra -Werror -march=armv7-a -mfloat-abi=hard -mfpu=neon
CFLAGS += -std=c11 -I. -I../driver/uio
BUILD_DIR := build
LIB := $(BUILD_DIR)/libneurax_bsp.a
UIO_OBJ := $(BUILD_DIR)/neurax_uio_user.o
BSP_OBJ := $(BUILD_DIR)/neurax_bsp.o
REG_TEST := $(BUILD_DIR)/neurax_register_test
ID_READER := $(BUILD_DIR)/neurax_id_read

.PHONY: all lib test clean
all: lib test

$(BUILD_DIR):
	mkdir -p $@

$(UIO_OBJ): ../driver/uio/neurax_uio_user.c ../driver/uio/neurax_uio_user.h \
		../driver/uio/msgdma_uio.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BSP_OBJ): neurax_bsp.c neurax_bsp.h neurax_regs.h neurax_ram_layout.h \
		../driver/uio/neurax_uio_user.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(LIB): $(UIO_OBJ) $(BSP_OBJ)
	$(AR) rcs $@ $^

lib: $(LIB)

$(REG_TEST): ../tests/board/neurax_register_test.c $(LIB) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(LIB) -o $@

$(ID_READER): ../tests/board/neurax_id_read.c $(LIB) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(LIB) -o $@

test: $(REG_TEST) $(ID_READER)

clean:
	rm -rf $(BUILD_DIR)
