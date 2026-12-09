#!/usr/bin/env python3
"""Read a raw float32 classification output and print its top class scores."""

from __future__ import annotations

import argparse
import math
import struct
import sys
from pathlib import Path

def load_known_labels() -> dict[int, str]:
    path = Path(__file__).with_name("imagenet_classes.txt")
    labels = path.read_text(encoding="utf-8-sig").splitlines()
    if len(labels) != 1000:
        raise ValueError(f"built-in ImageNet label file must contain 1000 labels, got {len(labels)}")
    if any(not label.strip() for label in labels):
        raise ValueError("built-in ImageNet label file contains an empty label")
    return {index: label.strip() for index, label in enumerate(labels)}


try:
    KNOWN_LABELS = load_known_labels()
except (OSError, ValueError) as exc:
    raise SystemExit(f"could not load built-in ImageNet labels: {exc}") from exc


def load_scores(path: Path, byte_order: str) -> list[float]:
    data = path.read_bytes()
    if not data or len(data) % 4:
        raise ValueError(f"input must contain a non-empty sequence of float32 values; got {len(data)} bytes")
    prefix = "<" if byte_order == "little" else ">"
    scores = [item[0] for item in struct.iter_unpack(prefix + "f", data)]
    if not all(math.isfinite(score) for score in scores):
        raise ValueError("input contains non-finite float32 values")
    return scores


def load_labels(path: Path, score_count: int) -> list[str]:
    labels = path.read_text(encoding="utf-8-sig").splitlines()
    if len(labels) != score_count:
        raise ValueError(
            f"label file has {len(labels)} lines; expected {score_count} "
            "labels in class-index order"
        )
    if any(not label.strip() for label in labels):
        raise ValueError("label file contains an empty label")
    return [label.strip() for label in labels]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="raw contiguous float32 model output")
    parser.add_argument("--labels", type=Path,
                        help="optional text file with one class label per line")
    parser.add_argument("--top", type=int, default=3,
                        help="number of highest-scoring classes to print (default: 3)")
    parser.add_argument("--byte-order", choices=("little", "big"), default="little",
                        help="float32 byte order in input file (default: little)")
    args = parser.parse_args()

    try:
        if args.top <= 0:
            raise ValueError("--top must be positive")
        scores = load_scores(args.input, args.byte_order)
        labels = load_labels(args.labels, len(scores)) if args.labels else None
        top_indices = sorted(range(len(scores)), key=lambda index: (-scores[index], index))
        for rank, index in enumerate(top_indices[:args.top], start=1):
            label = labels[index] if labels else KNOWN_LABELS.get(index)
            result = f"{rank}. class={index} score={scores[index]:.9g}"
            if label:
                result += f" label={label}"
            print(result)
        return 0
    except (OSError, ValueError) as exc:
        print(f"class parsing failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
