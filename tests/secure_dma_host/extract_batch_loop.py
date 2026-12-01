#!/usr/bin/env python3
"""Extract the unchanged production ApiImpl::LoopMemcpyAsync body for regression tests."""
import argparse
from pathlib import Path

MARKER = "rtError_t ApiImpl::LoopMemcpyAsync("


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text()
    start = source.find(MARKER)
    if start < 0 or source.find(MARKER, start + 1) >= 0:
        raise ValueError("expected exactly one LoopMemcpyAsync definition")
    brace = source.find("{", start)
    if brace < 0:
        raise ValueError("missing LoopMemcpyAsync body")
    depth = 0
    for pos in range(brace, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                args.output.parent.mkdir(parents=True, exist_ok=True)
                args.output.write_text("// Generated from " + str(args.source) + "\n" + source[start : pos + 1] + "\n")
                return
    raise ValueError("unterminated LoopMemcpyAsync body")


if __name__ == "__main__":
    main()
