# Neurax board tests

These board workloads are BSP clients. FPGA register semantics, accelerator
configuration, RAM layout, and DATA_SC/DATA_READ readback live in
`software/bsp`; UIO discovery, coherent buffers, and mSGDMA descriptor handling
live in `software/driver/uio`.

## Build

From the repository root, run `make -C software/tests/board`. ARM binaries are
written to `software/tests/board/build/`. This also builds the BSP archive.

- `neurax_test_conv` — 100×100 edge convolution; expects `input_pixels.bin` in
  the working directory or the existing UIO fixture location.
- `neurax_test_activation` — ReLU and Linear Q24.8 checks.
- `neurax_test_pooling` — MAX, AVERAGE, MIN, and SUM checks.
- `neurax_test_pipeline` — Conv→ReLU→MAX, ReLU→MIN, or Conv→SUM; accepts an
  optional case name.
- `neurax_register_test` — read/write check of safe configuration registers;
  it never starts the accelerator and restores previous values.
- `neurax_id_read` — reads only register 15 through a bridge-only mapping; it
  does not open or reset the DMA engines.

Load the generic UIO module and `neurax_uio.ko` before running BSP-backed
workloads. The ID reader only requires access to `/dev/mem` and the LW bridge.
