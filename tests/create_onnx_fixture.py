#!/usr/bin/env python3
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

output_path = sys.argv[1]
X = helper.make_tensor_value_info("X", TensorProto.FLOAT, [1, 2])
Y = helper.make_tensor_value_info("Y", TensorProto.FLOAT, [1, 3])
weights = numpy_helper.from_array(
    np.asarray([[1.0, 0.0, 1.0], [0.0, 1.0, 1.0]], dtype=np.float32), "W")
bias = numpy_helper.from_array(
    np.asarray([0.0, 0.0, 0.0], dtype=np.float32), "B")
nodes = [
    helper.make_node("Gemm", ["X", "W", "B"], ["G"], name="fixture-gemm"),
    helper.make_node("Softmax", ["G"], ["Y"], axis=1, name="fixture-softmax"),
]
graph = helper.make_graph(nodes, "neurax-fixture", [X], [Y], [weights, bias])
model = helper.make_model(
    graph,
    opset_imports=[helper.make_opsetid("", 13)],
    producer_name="neurax-test",
)
model = onnx.shape_inference.infer_shapes(model)
onnx.checker.check_model(model)
onnx.save(model, output_path)
