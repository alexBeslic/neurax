TOOLCHAIN_DIR := $(realpath ../../toolchain/gcc-arm-10.2-2020.11-x86_64-arm-none-linux-gnueabihf)
CROSS_COMPILE ?= $(TOOLCHAIN_DIR)/bin/arm-none-linux-gnueabihf-
HOST_CC ?= cc
AR := $(CROSS_COMPILE)ar
CC := $(CROSS_COMPILE)gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror
BUILD_DIR := build
LIB := $(BUILD_DIR)/libneurax_hps_runtime.a
TEST_BIN := $(BUILD_DIR)/neurax_hps_ops_test
TILING_TEST_BIN := $(BUILD_DIR)/neurax_tiling_test
ACTIVATION_LAYOUT_TEST_BIN := $(BUILD_DIR)/neurax_activation_layout_test

.PHONY: all test test-model runner clean

all: $(LIB)

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/neurax_hps_ops.o: neurax_hps_ops.c neurax_hps_ops.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/neurax_graph.o: neurax_graph.c neurax_graph.h neurax_hps_ops.h neurax_tiling.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/neurax_tiling.o: neurax_tiling.c neurax_tiling.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/neurax_uio_backend.o: neurax_uio_backend.c neurax_uio_backend.h neurax_graph.h \
		neurax_hps_ops.h neurax_tiling.h ../bsp/neurax_bsp.h \
		../bsp/neurax_regs.h ../bsp/neurax_ram_layout.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -I../bsp -I../driver/uio -c $< -o $@

$(BUILD_DIR)/neurax_bsp.o: ../bsp/neurax_bsp.c ../bsp/neurax_bsp.h \
		../bsp/neurax_regs.h ../bsp/neurax_ram_layout.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -I../bsp -I../driver/uio -c $< -o $@

$(BUILD_DIR)/neurax_uio_user.o: ../driver/uio/neurax_uio_user.c \
		../driver/uio/neurax_uio_user.h ../driver/uio/msgdma_uio.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -I../bsp -I../driver/uio -c $< -o $@

$(BUILD_DIR)/neurax_model.o: neurax_model.c neurax_model.h neurax_graph.h neurax_tiling.h | $(BUILD_DIR)
	$(CC) -std=c11 $(CFLAGS) -c $< -o $@

$(LIB): $(BUILD_DIR)/neurax_hps_ops.o $(BUILD_DIR)/neurax_graph.o \
		$(BUILD_DIR)/neurax_tiling.o $(BUILD_DIR)/neurax_uio_backend.o \
		$(BUILD_DIR)/neurax_model.o $(BUILD_DIR)/neurax_bsp.o \
		$(BUILD_DIR)/neurax_uio_user.o
	$(AR) rcs $@ $^

$(TEST_BIN): neurax_hps_ops.c neurax_hps_ops.h neurax_graph.c neurax_graph.h \
		neurax_tiling.c neurax_tiling.h ../../tests/neurax_hps_ops_test.c | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -I. \
		neurax_hps_ops.c neurax_graph.c neurax_tiling.c \
		../../tests/neurax_hps_ops_test.c -lm \
		-o $@

$(TILING_TEST_BIN): neurax_tiling.c neurax_tiling.h ../../tests/neurax_tiling_test.c | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -I. \
		neurax_tiling.c ../../tests/neurax_tiling_test.c -lm -o $@

$(ACTIVATION_LAYOUT_TEST_BIN): ../../tests/neurax_activation_layout_test.c \
		../driver/uio/neurax_ram_layout.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -I. $< -o $@

test: $(TEST_BIN) $(TILING_TEST_BIN) $(ACTIVATION_LAYOUT_TEST_BIN)
	$(TEST_BIN)
	$(TILING_TEST_BIN)
	$(ACTIVATION_LAYOUT_TEST_BIN)

$(BUILD_DIR)/model_fixture.onnx: ../../tests/create_onnx_fixture.py | $(BUILD_DIR)
	python3 ../../tests/create_onnx_fixture.py $@

$(BUILD_DIR)/full_model_fixture.onnx: ../../tests/create_onnx_full_fixture.py | $(BUILD_DIR)
	python3 ../../tests/create_onnx_full_fixture.py $@

$(BUILD_DIR)/model_fixture.nxb: $(BUILD_DIR)/model_fixture.onnx ../../tools/onnx_to_neurax.py
	python3 ../../tools/onnx_to_neurax.py $< $@

$(BUILD_DIR)/full_model_fixture.nxb: $(BUILD_DIR)/full_model_fixture.onnx ../../tools/onnx_to_neurax.py
	python3 ../../tools/onnx_to_neurax.py $< $@

$(BUILD_DIR)/neurax_model_test: neurax_model.c neurax_model.h neurax_graph.c \
		neurax_graph.h neurax_hps_ops.c neurax_hps_ops.h neurax_tiling.c neurax_tiling.h \
		../../tests/neurax_model_test.c | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -I. \
		neurax_model.c neurax_graph.c neurax_hps_ops.c neurax_tiling.c \
		../../tests/neurax_model_test.c -lm -o $@

$(BUILD_DIR)/neurax_model_metadata_test: neurax_model.c neurax_model.h neurax_graph.c \
		neurax_graph.h neurax_hps_ops.c neurax_hps_ops.h neurax_tiling.c neurax_tiling.h \
		../../tests/neurax_model_metadata_test.c | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -I. \
		neurax_model.c neurax_graph.c neurax_hps_ops.c neurax_tiling.c \
		../../tests/neurax_model_metadata_test.c -lm -o $@

$(BUILD_DIR)/neurax_model_full_test: neurax_model.c neurax_model.h neurax_graph.c \
		neurax_graph.h neurax_hps_ops.c neurax_hps_ops.h neurax_tiling.c neurax_tiling.h \
		../../tests/neurax_model_full_test.c | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -I. \
		neurax_model.c neurax_graph.c neurax_hps_ops.c neurax_tiling.c \
		../../tests/neurax_model_full_test.c -lm -o $@

.PHONY: test-model
test-model: $(BUILD_DIR)/neurax_model_test $(BUILD_DIR)/model_fixture.nxb \
		$(BUILD_DIR)/neurax_model_metadata_test $(BUILD_DIR)/full_model_fixture.nxb \
		$(BUILD_DIR)/neurax_model_full_test
	$(BUILD_DIR)/neurax_model_test $(BUILD_DIR)/model_fixture.nxb
	$(BUILD_DIR)/neurax_model_metadata_test $(BUILD_DIR)/full_model_fixture.nxb
	$(BUILD_DIR)/neurax_model_full_test $(BUILD_DIR)/full_model_fixture.nxb

$(BUILD_DIR)/neurax_run_model: neurax_run_model.c $(LIB) neurax_model.h neurax_uio_backend.h
	$(CC) -std=c11 $(CFLAGS) $< $(LIB) -lm -o $@

runner: $(BUILD_DIR)/neurax_run_model

$(BUILD_DIR)/neurax_benchmark: neurax_benchmark.c $(LIB) neurax_model.h neurax_uio_backend.h
	$(CC) -std=c11 $(CFLAGS) $< $(LIB) -lm -o $@

benchmark: $(BUILD_DIR)/neurax_benchmark

clean:
	rm -rf $(BUILD_DIR)
