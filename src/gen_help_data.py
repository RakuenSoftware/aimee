#!/usr/bin/env python3
"""Generate agent_help_data.h from docs/agent.md (shared by Make and CMake)."""

import os
import sys


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: gen_help_data.py <input-md> <output-header>\n")
        return 2
    src_path, dst_path = sys.argv[1], sys.argv[2]
    with open(src_path, "rb") as f:
        data = f.read()
    tmp_path = f"{dst_path}.{os.getpid()}.tmp"
    try:
        with open(tmp_path, "w", encoding="utf-8") as out:
            out.write("/* Auto-generated from docs/agent.md -- do not edit directly */\n")
            out.write("static const unsigned char agent_help_data[] = {\n")
            out.write(", ".join(f"0x{b:02x}" for b in data) + "};\n")
            out.write(f"static const unsigned int agent_help_data_len = {len(data)};\n")
        os.replace(tmp_path, dst_path)
    finally:
        if os.path.exists(tmp_path):
            os.unlink(tmp_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
