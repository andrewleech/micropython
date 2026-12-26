# This file is part of the MicroPython project, http://micropython.org/
#
# The MIT License (MIT)
#
# Copyright (c) 2026 MicroPython Contributors
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

"""Generate the headers that a Zephyr build generates, without a Zephyr build.

usage: gen_headers.py ZEPHYR_BASE OUTPUT_DIR DEVICETREE [--deps]

DEVICETREE is copied to OUTPUT_DIR/zephyr/devicetree_generated.h. Add OUTPUT_DIR to the
include path. autoconf.h is not written here, see gen_autoconf.py. Needs only the Python
standard library. Files are written only when their content changes.
"""

import argparse
import pathlib
import re
import subprocess
import sys
import tempfile

# K_OBJ_* names are only used with CONFIG_USERSPACE.
KOBJ_TYPES = "/* No kernel object types, CONFIG_USERSPACE is off. */\n"

# Zephyr reads these from a compiled object. They follow the structs in lib/heap/heap.h,
# for a heap with CONFIG_SYS_HEAP_SMALL_ONLY on 32 bit, and without on 64 bit.
HEAP_CONSTANTS = """\
#ifndef __GEN_HEAP_CONSTANTS_H__
#define __GEN_HEAP_CONSTANTS_H__
#define ___z_heap_struct_SIZEOF 0x10
#define ___z_heap_bucket_SIZEOF 0x4
#define ___z_heap_chunk_unit_SIZEOF 0x8
#define ___z_heap_trailer_SIZEOF 0x0
#if __SIZEOF_POINTER__ == 8
#define ___z_heap_hdr_SIZEOF 0x8
#define ___z_heap_ftr_SIZEOF 0x8
#define ___z_heap_min_chunk_SIZEOF 0x2
#else
#define ___z_heap_hdr_SIZEOF 0x4
#define ___z_heap_ftr_SIZEOF 0x4
#define ___z_heap_min_chunk_SIZEOF 0x1
#endif
#endif
"""


def version_h(zephyr):
    text = (zephyr / "VERSION").read_text()
    field = dict(re.findall(r"^(\w+) *= *(\S*)", text, re.MULTILINE))
    major, minor, patch, tweak = (
        int(field[k] or 0)
        for k in ("VERSION_MAJOR", "VERSION_MINOR", "PATCHLEVEL", "VERSION_TWEAK")
    )
    extra = field["EXTRAVERSION"]
    number = major << 16 | minor << 8 | patch
    string = f"{major}.{minor}.{patch}" + (f"-{extra}" if extra else "")
    return f"""\
#ifndef _KERNEL_VERSION_H_
#define _KERNEL_VERSION_H_
#define ZEPHYR_VERSION_CODE {number}
#define ZEPHYR_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + (c))
#define KERNELVERSION {number << 8 | tweak:#x}
#define KERNEL_VERSION_NUMBER {number:#x}
#define KERNEL_VERSION_MAJOR {major}
#define KERNEL_VERSION_MINOR {minor}
#define KERNEL_PATCHLEVEL {patch}
#define KERNEL_TWEAK {tweak}
#define KERNEL_VERSION_STRING "{string}"
#define KERNEL_VERSION_EXTENDED_STRING "{string}+{tweak}"
#define KERNEL_VERSION_TWEAK_STRING "{string}+{tweak}"
#define BUILD_VERSION v{string}
#endif
"""


def syscall_headers(zephyr):
    """Run Zephyr's two scripts, return {path below zephyr/: text}."""
    scripts = zephyr / "scripts" / "build"
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        out = tmp / "out"
        (out / "syscalls").mkdir(parents=True)
        for cmd in (
            [scripts / "parse_syscalls.py", "--scan", zephyr / "include"]
            + ["--json-file", tmp / "syscalls.json", "--tag-struct-file", tmp / "tags.json"],
            [scripts / "gen_syscalls.py", "--json-file", tmp / "syscalls.json"]
            + ["--base-output", out / "syscalls", "--syscall-dispatch", tmp / "dispatch.c"]
            + ["--syscall-list", out / "syscall_list.h"],
        ):
            subprocess.run([sys.executable, *cmd], check=True, stdout=subprocess.DEVNULL)
        return {p.relative_to(out): p.read_text() for p in out.rglob("*.h")}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("zephyr", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("devicetree", type=pathlib.Path, help="header with the devicetree")
    parser.add_argument("--deps", action="store_true", help="print the files that were read")
    args = parser.parse_args()
    zephyr = args.zephyr.resolve()

    files = syscall_headers(zephyr)
    files["version.h"] = version_h(zephyr)
    files["kobj-types-enum.h"] = KOBJ_TYPES
    files["heap_constants.h"] = HEAP_CONSTANTS
    files["offsets.h"] = "/* Struct offsets for assembly code, there is none. */\n"
    files["devicetree_generated.h"] = args.devicetree.read_text()

    base = args.output / "zephyr"
    for name, text in files.items():
        path = base / name
        if not path.exists() or path.read_text() != text:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)

    if args.deps:
        print(pathlib.Path(__file__).resolve())
        print(args.devicetree.resolve())
        print(zephyr / "VERSION")
        for path in sorted((zephyr / "scripts" / "build").glob("*_syscalls.py")):
            print(path)
        for path in sorted((zephyr / "include").rglob("*.h")):
            if b"__syscall" in path.read_bytes():
                print(path)


if __name__ == "__main__":
    main()
