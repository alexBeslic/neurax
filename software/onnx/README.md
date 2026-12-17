# Neurax HPS ONNX operator kernels

This directory contains float32 CPU kernels for ONNX operators that are not
implemented in the FPGA datapath. The intended split is:

- FPGA: Conv, MaxPool, and ReLU tensors of every size through the existing
  UIO/mSGDMA interface.
- HPS: LRN, Gemm, Softmax, inference Dropout, and Reshape shape handling.

Tensors are contiguous float32 allocated in HPS system memory (DDR-backed Linux
process memory). The ordered graph scheduler runs the HPS operators directly. Conv
nodes use a bounded spatial/channel tile planner;
`neurax_uio_backend_conv_tile` transfers
each tile through the existing coherent UIO buffers, configures the accelerator,
and reads the result back. ReLU and supported MaxPool variants use the graph callback
`neurax_uio_backend_execute`. Model tensors remain in HPS DDR-backed process memory;
the 1 MiB coherent TX/RX buffers are staging buffers, and mSGDMA descriptors remain
limited to 4 KiB.

## Current hardware contract and limits

- The FPGA supports runtime Conv/MaxPool frame dimensions up to 100x100. The
  software selects compact dimensions for small feature maps, writes height/width
  to `REG_CONFIG` (`[31:16]`/`[15:0]`), and transfers only the active RAM layout.
  Effective Conv kernels must be square and at most 11x11; stride must be equal
  in both axes.
- Conv tile channels are split to respect the 16-channel hardware limit and the
  65,536-word RAM layout. Grouped Conv is handled by the software tile planner.
  Each tile adaptively scales its input and weights within the Q24.8 and output
  bounds, then restores the result before partial channel tiles are accumulated
  in HPS memory. Bias is supplied only on the final input-channel tile.
- ReLU is split into flat chunks of at most 32,768 values. Each FPGA pass stores
  input and output simultaneously, so one pass is limited to half of the 65,536-word
  RAM; larger tensors are processed by repeated FPGA passes, with no HPS ReLU
  fallback. Each nonzero chunk is scaled to use the signed Q24.8 range, then
  restored after FPGA processing; this uses ReLU's positive-scale property and
  reduces quantization error. MaxPool supports dilation-1 pooling
  with frame dimensions at most 100x100, square windows/equal strides up to 8, and
  explicit padding smaller than the window. Padding is materialized in the staged
  frame as the minimum signed Q24.8 value, preserving max semantics. It is split by
  batch and channels. Ceil mode and unsupported auto-padding variants return an error.
- `neurax_uio_backend_open(byte_swap_words)` controls the observed board data
  byte-order workaround. Select the value only after checking the exact RBF running
  on the board. The backend has not yet been validated end-to-end on hardware; the
  existing DMA first-beat alignment issue also needs on-board confirmation.
- ONNX protobuf parsing is an offline host-side conversion step. The converter
  supports static-shape float graphs containing Conv, Relu, MaxPool, LRN, Reshape,
  Flatten, Gemm, Dropout, Identity, and Softmax; unsupported operators, dynamic
  shapes, or unsupported MaxPool settings are rejected during conversion or
  execution rather than silently falling back to CPU.

Implemented APIs:

- `neurax_hps_lrn_nchw`: ONNX LRN over the channel dimension of NCHW tensors.
- `neurax_hps_gemm`: ONNX Gemm with transpose flags and scalar, row-vector, or
  full-matrix C input.
- `neurax_hps_softmax`: numerically stable softmax over a contiguous axis.
- `neurax_hps_dropout_identity`: inference-mode Dropout identity.
- `neurax_hps_reshape_dims`: resolve ONNX Reshape dimensions without moving data.
- `neurax_tensor_alloc` / `neurax_graph_run`: allocate HPS tensor storage and execute
  a preconstructed ordered graph with explicit FPGA callback dispatch.
- `neurax_conv2d_tiled_f32`: host-side NCHW/OIHW to NHWC/HWIO tile conversion,
  channel/group splitting, padding/dilation handling, and output accumulation.
- `neurax_uio_backend_open`, `neurax_uio_backend_conv_tile`, and
  `neurax_uio_backend_execute`: board-specific FPGA callbacks using the existing UIO
  and mSGDMA test transport.

Build the ARM static library with `make`; run native unit tests with `make test`.
The tests cover HPS kernels, graph dispatch, grouped/dilated/asymmetrically padded
Conv tiling, channel partials, RAM-limit rejection, and the callback contract via a
host mock. They do not replace a board run or Quartus timing/fit validation.

## ONNX conversion and board runner

Install the host exporter dependencies from `requirements-export.txt`, then convert
the ONNX file to an NXB1 bundle with `python3 ../../tools/onnx_to_neurax.py model.onnx model.nxb`
from this directory. Build the target executable with `make runner`. The runner
expects exactly one model input and output and raw contiguous float32 input data;
preprocessing is the caller's responsibility. Select `swap` or `native` for the
measured byte order of the exact RBF on the board. The bundle stores all supported
float initializers and static tensor shapes in a portable little-endian format.
Set `NEURAX_TRACE_TENSORS=1` when running the executable to log each graph node's
output range and non-finite value count; this helps locate numerical divergence.
For exact layer comparisons, create a writable dump directory on the board and set
`NEURAX_DUMP_TENSORS_DIR` to it as well. The runner writes each graph output as
`node_00.f32`, `node_01.f32`, etc. Copy that directory to the host and compare it
with `python3 ../../tests/compare_onnx_intermediates.py model.onnx input.f32 dump_dir`.
The node order matches the ONNX graph order; the report identifies the first layer
where FPGA values diverge from ONNX Runtime.

For local checks, run `make test test-model` to exercise the HPS kernels and graph
scheduler with unit fixtures and mock FPGA callbacks. To validate a board result,
copy the exact `input.f32` and `output.f32` from that run to this directory, install
ONNX Runtime (`python3 -m pip install onnxruntime` if needed), then compare against
the original ONNX model with
`python3 ../../tests/compare_onnx_outputs.py ../../tests/bvlcalexnet-12.onnx input.f32 output.f32`.
The comparison reports top-5 indices, top-1 agreement, and numerical error. Do not
compare against a different image or preprocessing result.

## CPU vs CPU+FPGA benchmark

Build the benchmark with `make benchmark` on the target. Run it with:

```sh
./build/neurax_benchmark model.nxb input.f32 100 native
```

The last argument is `swap` or `native` and selects the FPGA board byte-order
mode. The benchmark reloads and initializes the model once for each mode, executes
one warm-up graph run, then measures `iterations` graph executions. Conv, ReLU,
and MaxPool use software kernels in the `cpu` mode. In `cpu_fpga` mode, those
operations use the existing UIO/mSGDMA FPGA callbacks. Other ONNX operators are
CPU-executed in both modes.

The CSV result prints average graph time for both modes and the CPU/FPGA speedup.
For a stable comparison, run on the target board, keep the board state unchanged,
and use the same model, input, RBF, and iteration count for both modes.

Convert an image to the model's one-image input tensor with
`python3 ../../tools/image_to_f32.py photo.jpg input.f32 --model model.onnx`.
The converter reads a static rank-4, batch-1 float32 input shape from the ONNX file
and detects NCHW/NHWC when unambiguous. With `--profile auto` (the default), a model
filename containing `bvlcalexnet` selects BGR, byte-range pixels and the tested
`[104,117,123]` channel means; other models retain the generic ImageNet RGB
normalization. It then resizes the shorter edge to 256 and center-crops. For
`n01819313_sulphur-crested_cockatoo.JPEG`, the BVLC AlexNet profile gave class 89
(cockatoo, score about 0.9993), while the generic RGB profile gave class 149
(dugong, about 0.0159). The scalar Caffe means approximate the model's original
mean image. Use `--profile imagenet-rgb` or `--profile bvlc-alexnet` to force a
profile. You can override individual settings with `--resize-shorter`, `--scale`,
`--mean`, `--std`, and `--channel-order`; means/stds must be given in the selected
channel order. Use `--resize-shorter 0` for a direct resize. The output is raw
little-endian float32 with no header, ready for the runner.

Convert an image-shaped float32 tensor back to PNG/JPEG with
`python3 ../../tools/f32_to_image.py output.f32 result.png --model model.onnx`.
The model must have one static rank-4, batch-1 output with 1 or 3 channels; or
provide `--height`, `--width`, `--channels`, and optionally `--layout` directly.
By default the tensor is interpreted as values in the 0..1 range and clipped to
make an 8-bit image. To reverse the preprocessing above, pass the matching
`--scale`, `--mean`, and `--std`; for example use `--scale 0.0039215686
--mean 0.485,0.456,0.406 --std 0.229,0.224,0.225` and keep `--value-range unit`.
Use `--value-range byte` when the de-normalized tensor is already in 0..255.
This utility is for image-like outputs, not classification logits or arbitrary
tensor shapes. It checks that the raw file contains exactly the expected number
of little-endian float32 values; use `--byte-order big` for big-endian files.

Run the host ONNX-export/model-load test with `make test-model`; it generates a tiny
Gemm→Softmax model and a full operator-chain fixture, converts both, loads their
weights/shapes, and executes the latter with mock FPGA callbacks. An actual model
file and board run are still required to validate the user's exact network and DMA path.
