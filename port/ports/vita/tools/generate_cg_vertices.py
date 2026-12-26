#!/usr/bin/env python3
"""Translate the pinned recovered VS expressions, with a closed expression grammar."""
import argparse
import re
from pathlib import Path


def translate_blobs(source):
    matches = list(re.finditer(r"^void f(\d+)\(\)\{[^\n]*\n(.*?)^\}", source, re.M | re.S))
    if not matches or [int(m[1]) for m in matches] != list(range(len(matches))):
        raise ValueError("Non-contiguous or missing vertex blob inventory")
    allowed = {"vec4", "dot", "min", "max", "lessThan", "greaterThanEqual",
               "d3d_rcp", "d3d_rsq", "d3d_lit", "d3d_dst"}
    result = []
    for m in matches:
        body = m[2]
        calls = set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", body))
        if calls - allowed:
            raise ValueError(f"Unknown vertex expression calls: {sorted(calls - allowed)}")
        if re.search(r"\b(layout|uniform|discard|while|for|return)\b|[{}]", body):
            raise ValueError("Unexpected vertex expression structure")
        if re.search(r"\bC\s*\[", re.sub(r"\bC\[(\d+)\]", "", body)):
            raise ValueError("Indirect or malformed vertex constants")
        # Every register subscript must be a bounded literal. Reject an
        # extension rather than accidentally emitting dynamic GPU array access.
        for array, limit in (("R", 12), ("V", 16), ("C", 256), ("oD", 2), ("oT", 8)):
            uses = list(re.finditer(r"\b" + array + r"\[(\d+)\]", body))
            if any(int(u[1]) >= limit for u in uses):
                raise ValueError("Vertex register outside recovered bounds")
            if re.search(r"\b" + array + r"\s*\[", re.sub(r"\b" + array + r"\[\d+\]", "", body)):
                raise ValueError("Indirect or malformed vertex register")
        for name in re.findall(r"\b[A-Za-z_]\w*\b", body):
            if name not in allowed | {"R", "V", "C", "oPos", "oFog", "oPts", "oD", "oT"} and not re.fullmatch(r"t\d+|[xyzw]{1,4}", name):
                raise ValueError(f"Unknown vertex expression identifier: {name}")
        constants = sorted({int(n) for n in re.findall(r"\bC\[(\d+)\]", body)})
        inputs = sorted({int(n) for n in re.findall(r"\bV\[(\d+)\]", body)})
        if any(n >= 256 for n in constants) or any(n >= 16 for n in inputs):
            raise ValueError("Vertex register outside recovered bounds")
        body = re.sub(r"\bvec4\b", "float4", body)
        body = re.sub(r"\bC\[(\d+)\]", r"C\1", body)
        result.append((body, constants, sum(1 << n for n in inputs)))
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("upstream", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    blobs = translate_blobs((args.upstream / "switch/shaders/pc_vs_uber_vsh.glsl").read_text())
    if len(blobs) != 73:
        raise ValueError(f"Expected 73 pinned vertex blobs, got {len(blobs)}")
    out = ["#pragma once\n#include <cstddef>\nnamespace outrun::vita {\n",
           "struct CgVertexBlob {const char* body;const unsigned* constants;std::size_t count;unsigned inputs;};\n"]
    for i, (_, constants, _) in enumerate(blobs):
        out.append(f"inline constexpr unsigned Cg_vs_regs{i}[]={{" + ",".join(map(str, constants or [0])) + "};\n")
    out.append("inline constexpr CgVertexBlob Cg_vs[]={\n")
    for i, (body, constants, inputs) in enumerate(blobs):
        body = re.sub(r"\b(R|V|oD|oT)\[(\d+)\]", r"\1\2", body)
        out.append(' {R"OR2VS(' + body + f')OR2VS",Cg_vs_regs{i},{len(constants)},{inputs}' + '},\n')
    out.append("};\n}\n")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("".join(out))


if __name__ == "__main__":
    main()
