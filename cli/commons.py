"""Write an assembler file that defines every COMMON block with its full size (macOS).

The routines of NASTRAN declare the same COMMON block with different lengths. A
linker must give it the largest one, and GNU ld does. The current linker of Apple
does not always: it gave open core, 512 MB in the main program, the size that
some subroutine declares. A real definition leaves it no choice.

usage: python commons.py OUTPUT.s OBJECT_OR_ARCHIVE...
"""
from __future__ import annotations

import re
import subprocess
import sys


def main() -> int:
    size: dict[str, int] = {}
    align: dict[str, int] = {}
    defined: set[str] = set()
    out = subprocess.run(["nm", "-m", *sys.argv[2:]], stdout=subprocess.PIPE, text=True, check=True).stdout
    for line in out.splitlines():
        m = re.match(r"([0-9a-f]+) \((.*?)\) (?:\(alignment 2\^(\d+)\) )?external (\S+)$", line)
        if not m:
            continue
        if m[2] == "common":
            size[m[4]] = max(size.get(m[4], 0), int(m[1], 16))
            align[m[4]] = max(align.get(m[4], 4), int(m[3] or 0))
        else:  # initialised in a BLOCK DATA unit
            defined.add(m[4])
    names = sorted(set(size) - defined)
    if "_zzzzzz_" not in names:
        sys.exit("commons.py: open core /ZZZZZZ/ not found in the output of nm -m")
    with open(sys.argv[1], "w") as f:
        for n in names:
            f.write(f"\t.globl {n}\n\t.zerofill __DATA,__bss,{n},{size[n]},{align[n]}\n")
    print(f"{len(names)} common blocks, open core {size['_zzzzzz_'] // 2**20} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
