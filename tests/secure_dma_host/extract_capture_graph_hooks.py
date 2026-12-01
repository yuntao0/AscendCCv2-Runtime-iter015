#!/usr/bin/env python3
"""Compile the production graph resource admission and replay bodies in a small fake runtime."""
import sys
from pathlib import Path


def extract(source: str, signature: str) -> str:
    start = source.find(signature)
    if start < 0 or source.find(signature, start + 1) >= 0:
        raise ValueError(f"expected one definition of {signature}")
    opening = source.find("{", start)
    depth = 0
    for pos in range(opening, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[start:pos + 1]
    raise ValueError(f"unterminated {signature}")


src = Path(sys.argv[1]).read_text()
parts = [extract(src, signature) for signature in (
    "rtError_t CaptureModel::ExecuteCommon(",
    "rtError_t CaptureModel::AddSecureDmaResource(",
    "bool CaptureModel::HasHostDrivenSecureDmaResources() const",
    "bool CaptureModel::HasExclusiveSecureDmaResources() const",
    "bool CaptureModel::RequiresSecureDmaDeviceCompletion() const",
    "void CaptureModel::ReleaseSecureDmaResources(bool executionStopped)",
    "void CaptureModel::CaptureModelExecuteFinish(const uint32_t errCode)",
)]
out = Path(sys.argv[2])
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text("// Extracted from production CaptureModel.\n" + "\n\n".join(parts) + "\n")
