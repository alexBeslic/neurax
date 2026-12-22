# Neurax UIO kernel module and low-level userspace transport build.
TOOLCHAIN_DIR := $(realpath ../../../toolchain/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf)
CROSS_COMPILE ?= $(TOOLCHAIN_DIR)/bin/arm-none-linux-gnueabihf-
KERNEL_SRC ?= $(realpath ../../../sdcard/kernel/linux-socfpga)
ARCH ?= arm
CC := $(CROSS_COMPILE)gcc
AR := $(CROSS_COMPILE)ar
CFLAGS ?= -O2 -Wall -Wextra -Werror
BUILD_DIR := build
TRANSPORT_OBJ := $(BUILD_DIR)/neurax_uio_user.o
TRANSPORT_LIB := $(BUILD_DIR)/libneurax_uio_transport.a
obj-m += neurax_uio.o

.PHONY: all module userspace install clean
all: module userspace

module:
	$(MAKE) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		-C $(KERNEL_SRC) M=$(CURDIR) modules

$(BUILD_DIR):
	mkdir -p $@

$(TRANSPORT_OBJ): neurax_uio_user.c neurax_uio_user.h msgdma_uio.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -c $< -o $@

$(TRANSPORT_LIB): $(TRANSPORT_OBJ)
	$(AR) rcs $@ $^

userspace: $(TRANSPORT_LIB)

UIO_KO := $(KERNEL_SRC)/drivers/uio/uio.ko
NFS_ROOT ?= .
install: module
	cp $(UIO_KO) $(NFS_ROOT)/
	cp neurax_uio.ko $(NFS_ROOT)/

clean:
	$(MAKE) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		-C $(KERNEL_SRC) M=$(CURDIR) clean
	rm -rf $(BUILD_DIR)
