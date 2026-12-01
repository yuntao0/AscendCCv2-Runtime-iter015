#!/usr/bin/env python3
"""Extract the actual Context secure policy and acquisition bodies into the build tree."""
import argparse
import re
from pathlib import Path


def body(source: str, marker: str) -> str:
    start = source.find(marker)
    if start < 0 or source.find(marker, start + 1) >= 0:
        raise ValueError(f"expected exactly one definition: {marker}")
    brace = source.find("{", start)
    if brace < 0:
        raise ValueError(f"missing body: {marker}")
    depth = 0
    for pos in range(brace, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[start : pos + 1]
    raise ValueError(f"unterminated body: {marker}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = args.source.read_text()
    match = re.search(r"^static bool SecureDmaRequestedByPolicy\([^\n]*\)", source, re.MULTILINE)
    if match is None:
        raise ValueError("SecureDmaRequestedByPolicy definition not found")
    policy = body(source, match.group())
    acquire = body(source, "rtError_t Context::AcquireSecureDmaEngine(")
    shutdown = body(source, "void Context::ShutdownSecureDmaEngine()")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("// Generated from " + str(args.source) + "\n" +
                           policy + "\n\n" + acquire + "\n\n" + shutdown + "\n")


if __name__ == "__main__":
    main()
