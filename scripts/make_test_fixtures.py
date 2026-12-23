#!/usr/bin/env python3
"""Write the small ONNX models some tests expect under tests/fixtures/.

The .onnx fixtures are git-ignored (tests/fixtures/*.onnx), so a fresh checkout
lacks them and four tests fail. This needs only the Python standard library: it
writes the ONNX protobuf by hand.

  tiny_add.onnx           Y = X + [1, 2, 3]   (X, Y float [1, 3])
  heavy/medium/light.onnx Y = Identity(X)     (shapes from the root arise.yaml)

usage: scripts/make_test_fixtures.py [OUTPUT_DIR]   (default: tests/fixtures)
These are synthetic stand-ins for loading and plumbing tests, not trained models.
"""
import os
import struct
import sys


def varint(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def field(num, wire, payload):
    return varint(num << 3 | wire) + payload


def vint(num, value):
    return field(num, 0, varint(value))


def msg(num, body):
    return field(num, 2, varint(len(body)) + body)


def text(num, value):
    return msg(num, value.encode())


def value_info(name, shape):
    dims = b"".join(msg(1, vint(1, d)) for d in shape)
    tensor_type = vint(1, 1) + msg(2, dims)  # elem_type FLOAT, shape
    return text(1, name) + msg(2, msg(1, tensor_type))


def model(inputs, outputs, nodes, initializers=b""):
    graph = b"".join(nodes) + text(2, "g") + initializers + b"".join(msg(11, i) for i in inputs) \
        + b"".join(msg(12, o) for o in outputs)
    return vint(1, 8) + msg(8, text(1, "") + vint(2, 13)) + msg(7, graph)


def node(op, ins, outs, name):
    return msg(1, b"".join(text(1, i) for i in ins) + b"".join(text(2, o) for o in outs) + text(3, name) + text(4, op))


def tiny_add():
    const = vint(1, 3) + vint(2, 1) + text(8, "C") + msg(9, struct.pack("<3f", 1.0, 2.0, 3.0))
    return model([value_info("X", [1, 3])], [value_info("Y", [1, 3])],
                 [node("Add", ["X", "C"], ["Y"], "add")], msg(5, const))


def identity(shape):
    return model([value_info("X", shape)], [value_info("Y", shape)], [node("Identity", ["X"], ["Y"], "id")])


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "tests", "fixtures")
    os.makedirs(out, exist_ok=True)
    files = {"tiny_add.onnx": tiny_add(),
             "heavy.onnx": identity([1, 3, 640, 640]),
             "medium.onnx": identity([1, 3, 480, 480]),
             "light.onnx": identity([1, 3, 320, 320])}
    for name, data in files.items():
        path = os.path.join(out, name)
        if os.path.exists(path):
            print("keep existing", path)
            continue
        with open(path, "wb") as f:
            f.write(data)
        print("wrote", path, len(data), "bytes")


if __name__ == "__main__":
    main()
