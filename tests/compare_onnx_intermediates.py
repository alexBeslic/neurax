#!/usr/bin/env python3
"""Compare per-node Neurax tensor dumps against ONNX Runtime intermediates."""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path, help="original ONNX model")
    parser.add_argument("input", type=Path, help="exact input.f32 used on the board")
    parser.add_argument("board_dump_dir", type=Path,
                        help="directory containing node_00.f32, node_01.f32, ...")
    args = parser.parse_args()

    model = onnx.shape_inference.infer_shapes(onnx.load(str(args.model)))
    original_output_names = {value.name for value in model.graph.output}
    value_info = {
        value.name: value
        for value in (*model.graph.input, *model.graph.value_info, *model.graph.output)
    }

    node_outputs: list[tuple[int, str, str]] = []
    for index, node in enumerate(model.graph.node):
        if not node.output or not node.output[0]:
            continue
        name = node.output[0]
        node_outputs.append((index, node.op_type, name))
        if name not in original_output_names:
            if name not in value_info:
                raise ValueError(f"ONNX shape inference has no type/shape for {name}")
            model.graph.output.append(value_info[name])
            original_output_names.add(name)

    session = ort.InferenceSession(
        model.SerializeToString(), providers=["CPUExecutionProvider"]
    )
    if len(session.get_inputs()) != 1:
        raise ValueError("comparison expects a model with one input")
    model_input = session.get_inputs()[0]
    if not all(isinstance(dimension, int) and dimension > 0
               for dimension in model_input.shape):
        raise ValueError(f"model input shape must be static; got {model_input.shape}")

    input_shape = tuple(model_input.shape)
    input_values = np.fromfile(args.input, dtype="<f4")
    expected_input_count = int(np.prod(input_shape))
    if input_values.size != expected_input_count:
        raise ValueError(
            f"{args.input}: has {input_values.size} values; expected {expected_input_count}"
        )
    reference_values = session.run(
        [name for _, _, name in node_outputs],
        {model_input.name: input_values.reshape(input_shape)},
    )

    missing: list[str] = []
    print("idx  op         output           n        max_abs       mean_abs       RMSE       cosine")
    for (index, op_type, name), reference in zip(node_outputs, reference_values):
        dump_path = args.board_dump_dir / f"node_{index:02}.f32"
        if not dump_path.is_file():
            missing.append(dump_path.name)
            continue
        reference = np.asarray(reference, dtype=np.float64).reshape(-1)
        board = np.fromfile(dump_path, dtype="<f4").astype(np.float64)
        if board.size != reference.size:
            print(f"{index:02} {op_type:10} {name:16} SIZE MISMATCH board={board.size} ref={reference.size}")
            continue
        if not np.all(np.isfinite(reference)) or not np.all(np.isfinite(board)):
            print(f"{index:02} {op_type:10} {name:16} NON-FINITE VALUES")
            continue

        diff = board - reference
        ref_norm = np.linalg.norm(reference)
        board_norm = np.linalg.norm(board)
        cosine = (
            np.dot(board, reference) / (board_norm * ref_norm)
            if ref_norm > 0.0 and board_norm > 0.0 else float("nan")
        )
        print(
            f"{index:02} {op_type:10} {name:16} {reference.size:7} "
            f"{np.max(np.abs(diff)):12.5g} {np.mean(np.abs(diff)):13.5g} "
            f"{np.sqrt(np.mean(diff * diff)):10.5g} {cosine:10.7f}"
        )

    if missing:
        print("Missing board dumps: " + ", ".join(missing))
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
