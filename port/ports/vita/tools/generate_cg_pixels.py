#!/usr/bin/env python3
"""Rewrite retained upstream pixel expressions into Cg fragments, fail closed.

Inputs are the pinned decomp's existing generated GLSL, never a retail file.
Output belongs under ignored generated/ or build directories.
"""
import argparse
import re
from pathlib import Path


def translate_blobs(source: str) -> list[str]:
    matches = list(re.finditer(r"^void f(\d+)\(\)\{[^\n]*\n(.*?)^\}", source, re.M | re.S))
    if not matches or [int(m[1]) for m in matches] != list(range(len(matches))):
        raise ValueError("Non-contiguous or missing pixel blob inventory")
    allowed = {"vec2", "vec3", "vec4", "clamp", "dot", "greaterThan", "mix",
               "sample_bump", "sample_stage", "sample_vspec"}
    result = []
    for m in matches:
        body = m[2]
        calls = set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", body))
        if calls - allowed:
            raise ValueError(f"Unknown pixel expression calls: {sorted(calls - allowed)}")
        if re.search(r"\b(layout|uniform|discard|while|for|return)\b|[{}]", body):
            raise ValueError("Unexpected pixel expression structure")
        for glsl, cg in (("vec2", "float2"), ("vec3", "float3"), ("vec4", "float4"), ("mix", "lerp")):
            body = re.sub(r"\b" + glsl + r"\b", cg, body)
        result.append(body)
    return result


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("upstream", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    out = ["#pragma once\nnamespace outrun::vita {\n"]
    for kind, count in (("ps11", 60), ("ps14", 44)):
        source = (args.upstream / "switch/shaders" / f"pc_{kind}_uber_fsh.glsl").read_text()
        bodies = translate_blobs(source)
        if len(bodies) != count:
            raise ValueError(f"Expected pinned {kind} inventory of {count}, got {len(bodies)}")
        out.append(f"inline constexpr const char* Cg_{kind}[]={{\n")
        out.extend('R"OR2CG(' + body + ')OR2CG",\n' for body in bodies)
        out.append("};\n")
    out.append("}\n")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("".join(out))


if __name__ == "__main__":
    main()
