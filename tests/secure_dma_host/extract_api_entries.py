#!/usr/bin/env python3
"""Extract unchanged ApiImpl function definitions for the API-body regression test.

The output is generated under a build directory; source is never rewritten.
"""
import argparse
from pathlib import Path

NAMES = ("MemCopySync", "MemCopySyncEx", "MemCopy2DSync", "MemcpyHostTask", "LoopMemcpyAsync")


def extract(source: str, name: str) -> str:
    marker = f"rtError_t ApiImpl::{name}("
    start = source.find(marker)
    if start < 0 or source.find(marker, start + 1) >= 0:
        raise ValueError(f"expected exactly one definition: {marker}")
    brace = source.find("{", start)
    if brace < 0:
        raise ValueError(f"missing body: {name}")
    depth = 0
    for pos in range(brace, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[start : pos + 1]
    raise ValueError(f"unterminated body: {name}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text()
    bodies = [extract(source, name) for name in NAMES]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("// Generated from " + str(args.source) + "\n" + "\n\n".join(bodies) + "\n")


if __name__ == "__main__":
    main()
