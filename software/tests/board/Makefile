# Build all board workloads and register utilities as BSP clients.
TOOLCHAIN_DIR := $(realpath ../../../toolchain/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf)
CROSS_COMPILE ?= $(TOOLCHAIN_DIR)/bin/arm-none-linux-gnueabihf-
CC := $(CROSS_COMPILE)gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror -march=armv7-a -mfloat-abi=hard -mfpu=neon
CFLAGS += -std=c11 -I../../bsp -I../../driver/uio
BUILD_DIR := build
BSP_LIB := ../../bsp/build/libneurax_bsp.a
TESTS := $(BUILD_DIR)/neurax_test_conv $(BUILD_DIR)/neurax_test_activation \
	$(BUILD_DIR)/neurax_test_pooling $(BUILD_DIR)/neurax_test_pipeline \
	$(BUILD_DIR)/neurax_register_test $(BUILD_DIR)/neurax_id_read

.PHONY: all clean bsp-lib
all: $(TESTS)

$(BUILD_DIR):
	mkdir -p $@

bsp-lib:
	$(MAKE) -C ../../bsp lib

$(BUILD_DIR)/neurax_test_conv: neurax_test_conv.c bsp-lib | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(BSP_LIB) -o $@

$(BUILD_DIR)/neurax_test_activation: neurax_test_activation.c bsp-lib | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(BSP_LIB) -o $@

$(BUILD_DIR)/neurax_test_pooling: neurax_test_pooling.c bsp-lib | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(BSP_LIB) -o $@

$(BUILD_DIR)/neurax_test_pipeline: neurax_test_pipeline.c bsp-lib | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(BSP_LIB) -o $@

$(BUILD_DIR)/neurax_register_test: neurax_register_test.c bsp-lib | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(BSP_LIB) -o $@

$(BUILD_DIR)/neurax_id_read: neurax_id_read.c bsp-lib | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(BSP_LIB) -o $@

clean:
	rm -rf $(BUILD_DIR)
