#!/usr/bin/env python3
"""Compare a board runner's float32 output with ONNX Runtime on the same input."""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np
import onnxruntime as ort


def read_f32(path: Path, expected_count: int | None = None) -> np.ndarray:
    values = np.fromfile(path, dtype="<f4")
    if expected_count is not None and values.size != expected_count:
        raise ValueError(
            f"{path}: contains {values.size} float32 values; expected {expected_count}"
        )
    return values


def top_indices(values: np.ndarray, count: int = 5) -> list[int]:
    count = min(count, values.size)
    return np.argsort(values)[-count:][::-1].tolist()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path, help="original ONNX model")
    parser.add_argument("input", type=Path, help="exact input.f32 used on the board")
    parser.add_argument("board_output", type=Path, help="output.f32 copied from the board")
    args = parser.parse_args()

    session = ort.InferenceSession(str(args.model), providers=["CPUExecutionProvider"])
    if len(session.get_inputs()) != 1 or len(session.get_outputs()) != 1:
        raise ValueError("comparison expects a model with one input and one output")

    model_input = session.get_inputs()[0]
    if not all(isinstance(dimension, int) and dimension > 0
               for dimension in model_input.shape):
        raise ValueError(f"model input shape must be static; got {model_input.shape}")
    input_shape = tuple(model_input.shape)
    input_values = read_f32(args.input, int(np.prod(input_shape)))
    reference = np.asarray(
        session.run(None, {model_input.name: input_values.reshape(input_shape)})[0],
        dtype=np.float32,
    ).reshape(-1)
    board = read_f32(args.board_output, reference.size)

    if not np.all(np.isfinite(reference)) or not np.all(np.isfinite(board)):
        raise ValueError("reference or board output contains NaN/Inf")

    difference = board.astype(np.float64) - reference.astype(np.float64)
    ref_norm = np.linalg.norm(reference.astype(np.float64))
    board_norm = np.linalg.norm(board.astype(np.float64))
    cosine = (
          float(np.dot(board.astype(np.float64), reference.astype(np.float64)) /
              (board_norm * ref_norm))
        if board_norm > 0 and ref_norm > 0 else float("nan")
    )
    ref_top = top_indices(reference)
    board_top = top_indices(board)

    print(f"input shape: {input_shape}; outputs: {reference.size}")
    print(f"reference range: [{reference.min():.9g}, {reference.max():.9g}]")
    print(f"board range:     [{board.min():.9g}, {board.max():.9g}]")
    print(f"max abs error: {np.max(np.abs(difference)):.9g}")
    print(f"mean abs error: {np.mean(np.abs(difference)):.9g}")
    print(f"RMSE: {np.sqrt(np.mean(difference * difference)):.9g}")
    print(f"cosine similarity: {cosine:.9g}")
    print(f"reference top-5: {[(i, float(reference[i])) for i in ref_top]}")
    print(f"board top-5:     {[(i, float(board[i])) for i in board_top]}")
    print(f"top-1 match: {ref_top[0] == board_top[0]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
