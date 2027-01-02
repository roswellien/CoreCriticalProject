"""Retain both widths of native alpha float controls in an embedded module.

glslang's spirv_execution_mode map keeps only the last width for each mode.
Add the missing binary32 declarations; do not modify any arithmetic instruction.
The embedded-module contract and spirv-val independently check the result.
"""

import re
import sys
from pathlib import Path


def embed(path: Path) -> None:
    source = path.read_text()
    prefix, separator, body = source.partition("{")
    if not separator or "uint32_t" not in prefix:
        raise ValueError("Expected a glslang uint32_t module header")
    body, separator, suffix = body.rpartition("}")
    if not separator:
        raise ValueError("Unterminated glslang module header")
    values = [int(word.strip(), 16) for word in body.split(",") if word.strip()]
    if len(values) < 5 or values[0] != 0x07230203:
        raise ValueError("Invalid SPIR-V module")
    entries: set[int] = set()
    modes: set[tuple[int, int, int]] = set()
    insertion = None
    offset = 5
    while offset < len(values):
        length, opcode = values[offset] >> 16, values[offset] & 65535
        if not length or length > len(values) - offset:
            raise ValueError("Truncated SPIR-V instruction")
        instruction = values[offset : offset + length]
        if opcode == 15:
            if length < 4 or instruction[1] != 5:
                raise ValueError("Expected a compute entry point")
            entries.add(instruction[2])
        if opcode == 16:
            insertion = offset + length
            if length == 4:
                modes.add(tuple(instruction[1:]))
        offset += length
    additions: list[int] = []
    if not entries or insertion is None:
        raise ValueError("Missing compute entry/modes")
    for entry in sorted(entries):
        for mode in (4459, 4461, 4462):
            if (entry, mode, 64) not in modes:
                raise ValueError("Source module lost required binary64 float controls")
            if (entry, mode, 32) not in modes:
                additions.extend((0x00040010, entry, mode, 32))
    result = values[:insertion] + additions + values[insertion:]
    # New instructions contain no new result IDs; bound and arithmetic are intact.
    if result[:insertion] + result[insertion + len(additions) :] != values:
        raise ValueError("Embedding changed existing instructions")
    rows = [
        ",".join(f"0x{word:08x}" for word in result[i : i + 8])
        for i in range(0, len(result), 8)
    ]
    path.write_text(prefix + "{\n" + ",\n".join(rows) + "\n}" + suffix)


if __name__ == "__main__":
    if len(sys.argv) != 2 or not re.fullmatch(
        r"native_alpha(?:_math_check|_init|_elements|_small|_large)?_comp\.h", Path(sys.argv[1]).name
    ):
        raise SystemExit("Expected one native alpha generated header")
    embed(Path(sys.argv[1]))
