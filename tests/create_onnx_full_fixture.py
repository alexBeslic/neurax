#!/usr/bin/env python3
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

output_path = sys.argv[1]
X = helper.make_tensor_value_info("X", TensorProto.FLOAT, [1, 1, 6, 6])
Y = helper.make_tensor_value_info("Y", TensorProto.FLOAT, [1, 3])
initializers = [
    numpy_helper.from_array(np.ones((2, 1, 2, 2), dtype=np.float32), "CW"),
    numpy_helper.from_array(np.zeros((2,), dtype=np.float32), "CB"),
    numpy_helper.from_array(np.asarray([1, 24], dtype=np.int64), "shape"),
    numpy_helper.from_array(np.asarray(0.25, dtype=np.float32), "ratio"),
    numpy_helper.from_array(np.asarray(False, dtype=np.bool_), "training"),
    numpy_helper.from_array(np.ones((24, 3), dtype=np.float32), "GW"),
    numpy_helper.from_array(np.zeros((3,), dtype=np.float32), "GB"),
]
nodes = [
    helper.make_node("Conv", ["X", "CW", "CB"], ["C"], name="conv",
                     dilations=[2, 2], pads=[1, 2, 0, 1], group=1),
    helper.make_node("Relu", ["C"], ["R"], name="relu"),
    helper.make_node("LRN", ["R"], ["L"], name="lrn", size=3),
    helper.make_node("MaxPool", ["L"], ["P"], name="pool",
                     kernel_shape=[2, 2], strides=[2, 2], pads=[0, 0, 1, 1]),
    helper.make_node("Reshape", ["P", "shape"], ["F"], name="reshape"),
    helper.make_node("Gemm", ["F", "GW", "GB"], ["G"], name="gemm"),
    helper.make_node("Dropout", ["G", "ratio", "training"], ["D"], name="dropout"),
    helper.make_node("Softmax", ["D"], ["Y"], name="softmax", axis=1),
]
graph = helper.make_graph(nodes, "neurax-full-fixture", [X], [Y], initializers)
model = helper.make_model(
    graph,
    opset_imports=[helper.make_opsetid("", 13)],
    producer_name="neurax-test",
)
model = onnx.shape_inference.infer_shapes(model)
onnx.checker.check_model(model)
onnx.save(model, output_path)
