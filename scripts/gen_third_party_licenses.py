#!/usr/bin/env python3
"""Regenerate third-party notices from vendored license files, embedded header grants, and the
sources of the fetched libraries that are redistributed.

The fetched texts are read from build/<preset>/_deps, so configure a graphical preset with the
importers on (win-mingw-debug or linux-vulkan-debug) first. Nothing is written when one is missing.
"""

import argparse
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parent.parent
VENDOR = ROOT / "engine" / "vendor"

LICENSE_FILENAMES = [
    "LICENSE",
    "LICENSE.txt",
    "LICENSE.md",
    "COPYING",
    "copying.txt",
    "License.txt",
]

# name -> (license identifier, full license text). Verified by reading the
# vendored header's own license comment — re-verify if the
# vendored version is ever bumped.
VENDORED_NO_LICENSE_FILE = {
    "miniaudio": (
        "Public Domain (Unlicense) OR MIT-0, dual-licensed — this project uses the Unlicense grant",
        """This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.

In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
(David Reid, https://github.com/mackron/miniaudio)""",
    ),
    "stb (stb_image.h)": (
        "Public Domain (Unlicense) OR MIT, dual-licensed — this project uses the Unlicense grant",
        """This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.

In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
(Sean Barrett and contributors, https://github.com/nothings/stb)""",
    ),
    "nlohmann/json": (
        "MIT",
        """MIT License

Copyright (c) 2013-2023 Niels Lohmann

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
(https://github.com/nlohmann/json)""",
    ),
    "vma (VulkanMemoryAllocator)": (
        "MIT",
        """Copyright (c) 2017-2025 Advanced Micro Devices, Inc. All rights reserved.
License: MIT
(https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions: the above copyright
notice and this permission notice shall be included in all copies or
substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS",
WITHOUT WARRANTY OF ANY KIND.""",
    ),
    "doctest": (
        "MIT",
        """Copyright (c) 2016-2023 Viktor Kirilov

Distributed under the MIT Software License
See accompanying file LICENSE.txt or copy at
https://opensource.org/licenses/MIT
(https://github.com/doctest/doctest — vendored as the single header doctest.h;
 no LICENSE.txt is included in this tree, text reproduced from the license
 statement in doctest.h's own header comment)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.""",
    ),
    "lz4": (
        "BSD 2-Clause",
        """LZ4 - Fast LZ compression algorithm
Copyright (C) 2011-2023, Yann Collet.

BSD 2-Clause License (http://www.opensource.org/licenses/bsd-license.php)

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

    * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

(https://github.com/lz4/lz4 — vendored under engine/vendor/lz4/)""",
    ),
}

# Libraries that cmake/deps fetches and that end up in an SDK or a packaged sample.
# name -> (where it is redistributed, files below _deps). A source file contributes its first
# comment block; any other file is taken whole.
FETCHED: dict[str, tuple[str, tuple[str, ...]]] = {
    "Assimp": (
        "Linked into SDKs built with MOSAIC_ENABLE_IMPORTERS=ON, together with the libraries it "
        "bundles under contrib/.",
        (
            "assimp-src/LICENSE",
            "assimp-src/contrib/Open3DGC/o3dgcCommon.h",
            "assimp-src/contrib/clipper/License.txt",
            "assimp-src/contrib/earcut-hpp/LICENSE",
            "assimp-src/contrib/openddlparser/LICENSE",
            "assimp-src/contrib/poly2tri/LICENSE",
            "assimp-src/contrib/pugixml/LICENSE.md",
            "assimp-src/contrib/rapidjson/license.txt",
            "assimp-src/contrib/unzip/unzip.h",
            "assimp-src/contrib/utf8cpp/doc/LICENSE",
        ),
    ),
    "SDL3 (Simple DirectMedia Layer)": (
        "Linked into graphical SDKs and samples, with its HIDAPI (used under the BSD-style "
        "license) and yuv2rgb code.",
        (
            "sdl3-src/LICENSE.txt",
            "sdl3-src/src/hidapi/LICENSE-bsd.txt",
            "sdl3-src/src/video/yuv2rgb/LICENSE",
        ),
    ),
    "volk": ("Linked into graphical SDKs and samples.", ("volk-src/LICENSE.md",)),
    "zlib": (
        "Linked into SDKs and samples when the system provides no zlib.",
        ("zlib-src/LICENSE",),
    ),
}

SOURCE_SUFFIXES = {".c", ".cpp", ".h", ".hpp"}

HEADER = """# Third-Party Licenses

Notices for the third-party code in `engine/vendor/` and for the libraries fetched by `cmake/deps/`
that are redistributed in an SDK or a packaged sample. Regenerate this file with
`python scripts/gen_third_party_licenses.py` after adding, removing, or upgrading a library.

The Slang compiler and the Vulkan headers are used at build time only and are not redistributed.

"""


def leading_comment(text: str) -> str:
    """The first block comment of a source file, without its delimiters."""
    match = re.match(r"\s*/\*(.*?)\*/", text, re.DOTALL)
    if not match:
        raise ValueError("the file does not start with a block comment")
    return match[1].strip()


def fetched_text(relative: str, deps_dirs: list[Path]) -> str:
    """The notice in one fetched file; every build tree that has the file must agree on it."""
    texts = set()
    for deps in deps_dirs:
        path = deps / relative
        if path.is_file():
            text = path.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
            if path.suffix in SOURCE_SUFFIXES:
                text = leading_comment(text)
            texts.add("\n".join(line.rstrip() for line in text.strip().split("\n")))
    if not texts:
        raise FileNotFoundError(f"{relative} is in no build tree; configure win-mingw-debug first")
    if len(texts) > 1:
        raise ValueError(f"build trees disagree on {relative}; reconfigure them or pass --deps")
    return texts.pop()


def fetched_entries(deps_dirs: list[Path]) -> list[tuple[str, str]]:
    entries = []
    for name, (use, files) in FETCHED.items():
        parts = [use]
        for relative in files:
            source = relative.replace("-src/", "/", 1)
            parts.append(f"--- {source} ---\n\n{fetched_text(relative, deps_dirs)}")
        entries.append((name, "\n\n".join(parts)))
    return entries


def find_license_file(vendor_dir: Path) -> Path | None:
    for name in LICENSE_FILENAMES:
        p = vendor_dir / name
        if p.exists():
            return p
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--deps",
        type=Path,
        action="append",
        help="a _deps directory to read, repeatable (default: build/*/_deps)",
    )
    args = parser.parse_args()
    entries = []  # (display_name, license_text)
    try:
        entries += fetched_entries(args.deps or sorted(ROOT.glob("build/*/_deps")))
    except (OSError, ValueError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1

    for vendor_dir in sorted(VENDOR.iterdir()):
        if not vendor_dir.is_dir():
            continue
        lic = find_license_file(vendor_dir)
        if lic is not None:
            entries.append(
                (
                    vendor_dir.name,
                    lic.read_text(encoding="utf-8", errors="replace").strip(),
                )
            )

    for name, (_license_id, text) in VENDORED_NO_LICENSE_FILE.items():
        entries.append((name, text.strip()))

    entries.append(
        (
            "stb TrueType (Dear ImGui variant)",
            "engine/vendor/stb/include/imstb_truetype.h is the Dear ImGui variant of "
            "stb_truetype, distributed under the embedded MIT/Unlicense grant. "
            "Its upstream and modification notices are preserved in the header.\n\n"
            + VENDORED_NO_LICENSE_FILE["stb (stb_image.h)"][1].strip(),
        )
    )

    entries.append(
        (
            "stb Vorbis (stb_vorbis.c v1.25)",
            "engine/vendor/stb/stb_vorbis.c, unmodified from https://github.com/nothings/stb, "
            "distributed under the embedded MIT/Unlicense grant.\n\n"
            + VENDORED_NO_LICENSE_FILE["stb (stb_image.h)"][1].strip(),
        )
    )

    entries.sort(key=lambda e: e[0].lower())

    lines = [HEADER]
    for name, text in entries:
        lines.append(f"## {name}\n")
        lines.append("```\n" + text + "\n```\n")

    lines.append(
        "## bc_compress (in-tree, not third-party)\n\n"
        "`vendor/bc_compress/bc_compress.h` carries no copyright/license header — "
        "it was written for this engine, not imported from an upstream project, "
        "and is listed here only so `vendor/` is fully accounted for.\n"
    )

    out_path = ROOT / "THIRD_PARTY_LICENSES.md"
    out_path.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print(f"wrote {out_path} ({len(entries)} libraries)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
