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

"""
Generate Zephyr's autoconf.h from its Kconfig files and a list of .conf
fragments. A later fragment overrides an earlier one.
"""

import argparse
import os
import sys


def load_kconfig(zephyr_dir, output_dir):
    script_dir = os.path.join(zephyr_dir, "scripts", "kconfig")
    if not os.path.isfile(os.path.join(script_dir, "kconfiglib.py")):
        sys.exit(f"gen_autoconf.py: error: no Zephyr in {zephyr_dir}, is the submodule there?")

    # Keep the bytecode out of the source tree.
    sys.pycache_prefix = os.path.join(output_dir, "__pycache__")
    sys.path.insert(0, script_dir)

    # Don't let the environment of another Zephyr build change the result.
    for name in ("CONFIG_", "KCONFIG_FUNCTIONS", "KCONFIG_DOC_MODE", "EDT_PICKLE"):
        os.environ.pop(name, None)
    os.environ["srctree"] = zephyr_dir
    os.environ["ZEPHYR_BASE"] = zephyr_dir

    import kconfiglib

    kconf = kconfiglib.Kconfig(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "Kconfig"),
        warn_to_stderr=False,
        suppress_traceback=True,
    )
    kconf.warn_assign_undef = True
    kconf.warn_assign_override = False
    kconf.warn_assign_redun = False
    return kconfiglib, kconf


def rejected_value(kconfiglib, sym):
    """Return a message if Kconfig did not accept the value from the fragments."""
    if sym.user_value is None:
        return None
    if sym.type == kconfiglib.BOOL:
        if sym.choice and sym.user_value == 2 and sym.choice.user_selection is not sym:
            # A later fragment selected another option of this choice.
            return None
        accepted = sym.tri_value == sym.user_value
        wanted = kconfiglib.TRI_TO_STR[sym.user_value]
    elif sym.type in (kconfiglib.INT, kconfiglib.HEX):
        base = kconfiglib._TYPE_TO_BASE[sym.type]
        accepted = sym.str_value and int(sym.str_value, base) == int(sym.user_value, base)
        wanted = sym.user_value
    else:
        accepted = sym.str_value == sym.user_value
        wanted = sym.user_value
    if accepted:
        return None

    message = f"CONFIG_{sym.name} is set to {wanted}, but Kconfig gives '{sym.str_value}'."
    unmet = [
        f"{kconfiglib.expr_str(dep)} (={kconfiglib.TRI_TO_STR[value]})"
        for dep, value in (
            (dep, kconfiglib.expr_value(dep))
            for dep in kconfiglib.split_expr(sym.direct_dep, kconfiglib.AND)
        )
        if value == 0
    ]
    if unmet:
        message += " Unmet dependencies: {}.".format(", ".join(unmet))
    if not any(node.prompt for node in sym.nodes):
        message += " It has no prompt, so only Kconfig can set it."
    selecting = [
        kconfiglib.expr_str(select)
        for select in kconfiglib.split_expr(sym.rev_dep, kconfiglib.OR)
        if kconfiglib.expr_value(select) > 0
    ]
    if selecting:
        message += " Selected by: {}.".format(", ".join(selecting))
    for low, high, condition, *_ in sym.ranges:
        if kconfiglib.expr_value(condition):
            message += f" The range is {low.str_value} to {high.str_value}."
            break
    return message


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--deps", action="store_true", help="print the files that were read")
    parser.add_argument("output", help="path of the header to write")
    parser.add_argument("zephyr_dir", help="path of the Zephyr source tree")
    parser.add_argument("conf", nargs="+", help=".conf fragments, in order")
    args = parser.parse_args()

    zephyr_dir = os.path.abspath(args.zephyr_dir)
    output_dir = os.path.dirname(os.path.abspath(args.output))
    os.makedirs(output_dir, exist_ok=True)

    kconfiglib, kconf = load_kconfig(zephyr_dir, output_dir)

    for conf in args.conf:
        if not os.path.isfile(conf):
            sys.exit(f"gen_autoconf.py: error: no such file: {conf}")
        # Kconfiglib also searches the Zephyr directory for a relative path.
        kconf.load_config(os.path.abspath(conf), replace=False)

    errors = []
    for sym in kconf.unique_defined_syms:
        message = rejected_value(kconfiglib, sym)
        if message:
            errors.append(message)
    errors.extend(kconf.warnings)
    if errors:
        for message in errors:
            print(f"gen_autoconf.py: error: {message}", file=sys.stderr)
        sys.exit(1)

    # This doesn't touch the file if the contents are the same.
    kconf.write_autoconf(
        args.output,
        header="// This file was generated by extmod/zephyr_ble/kconfig/gen_autoconf.py\n",
    )

    if args.deps:
        for path in [os.path.abspath(__file__)] + [os.path.abspath(c) for c in args.conf]:
            print(path)
        for path in kconf.kconfig_filenames:
            print(os.path.join(zephyr_dir, path))


if __name__ == "__main__":
    main()
