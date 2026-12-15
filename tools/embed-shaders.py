#!/usr/bin/env python3
"""Writes each shader source as a std::string_view named after its file.

Usage: embed-shaders.py OUTPUT SOURCE...

`effects/Shadow.glsl` becomes `kwx::render::shaders::Shadow_glsl`.
"""
import re
import sys
from pathlib import Path


def main() -> int:
    output, *sources = sys.argv[1:]
    parts = ["#pragma once\n\n#include <string_view>\n\nnamespace kwx::render::shaders {\n"]
    for source in sources:
        path = Path(source)
        name = re.sub(r"[^A-Za-z0-9]", "_", path.name)
        parts.append(
            f'\ninline constexpr std::string_view {name} = R"kwx({path.read_text()})kwx";\n')
    parts.append("\n} // namespace kwx::render::shaders\n")
    Path(output).write_text("".join(parts))
    return 0


if __name__ == "__main__":
    sys.exit(main())
