#!/usr/bin/env python3
"""Compiles GLSL ES sources to SPIR-V words for a C array initializer.

Usage: compile-shader.py GLSLC STAGE OUTPUT SOURCE...

The sources are joined, in order, into one program after a `#version 320 es`
line; the joined text is kept next to OUTPUT as OUTPUT.glsl for debugging.
"""
import subprocess
import sys
from pathlib import Path


def main() -> int:
    glslc, stage, output, *sources = sys.argv[1:]
    if not sources:
        print(__doc__, file=sys.stderr)
        return 2
    output_path = Path(output)
    joined = output_path.with_name(output_path.name + ".glsl")
    text = "#version 320 es\n" + "".join(Path(s).read_text() for s in sources)
    joined.write_text(text)
    return subprocess.call([
        glslc, "--target-env=vulkan1.3", "-O", f"-fshader-stage={stage}",
        "-mfmt=num", "-o", str(output_path), str(joined),
    ])


if __name__ == "__main__":
    sys.exit(main())
