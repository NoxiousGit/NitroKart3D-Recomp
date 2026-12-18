"""Expand local conditional branches in the large, flat AOT launch function."""

import argparse
from pathlib import Path
import re


INVERSE = dict(pair for a, b in (
    ("b.eq", "b.ne"), ("b.hs", "b.lo"), ("b.cs", "b.cc"), ("b.mi", "b.pl"),
    ("b.vs", "b.vc"), ("b.hi", "b.ls"), ("b.ge", "b.lt"), ("b.gt", "b.le"),
    ("cbz", "cbnz"), ("tbz", "tbnz"),
) for pair in ((a, b), (b, a)))
BRANCH = re.compile(
    r"^[ \t]*(b\.[a-z]+|cbn?z|tbn?z)[ \t]+([^\n]*?)(\.LBB\d+_\d+)(?:[ \t]*//[^\n]*)?$",
    re.M,
)
BLOCK = re.compile(r"^(\.LBB\d+_\d+):")
ALIGN = re.compile(r"^\s*\.p2align\s+(\d+)")
DATA = {".byte": 1, ".short": 2, ".hword": 2, ".word": 4, ".long": 4,
        ".inst": 4, ".quad": 8, ".xword": 8}


def far_branches(text):
    """Bound displacement with every expansion and alignment pad included."""
    address = 0
    position = 0
    blocks = {}
    branches = []
    for line in text.splitlines(keepends=True):
        fields = line.lstrip().split(None, 1)
        opcode = fields[0] if fields else ""
        if match := BLOCK.match(line):
            blocks[match[1]] = address
        elif match := BRANCH.fullmatch(line.rstrip("\r\n")):
            reach = 1 << (15 if match[1].startswith("tb") else 20)
            branches.append((position, address, match[3], reach))
            address += 8
        elif match := ALIGN.match(line):
            address += (1 << int(match[1])) - 1
        elif opcode in DATA:
            address += DATA[opcode] * (1 + fields[1].split("//", 1)[0].count(","))
        elif opcode in (".space", ".zero"):
            address += int(fields[1].split(",", 1)[0].split("//", 1)[0], 0)
        elif opcode and opcode[0].isalpha() and not opcode.endswith(":"):
            address += 4
        position += len(line)
    return {position for position, origin, target, reach in branches
            if target not in blocks or abs(blocks[target] - origin) >= reach - 4}


def relax(text, *, only_far=False):
    serial = 0
    far = far_branches(text) if only_far else None

    def expand(match):
        nonlocal serial
        opcode, operands, target = match.groups()
        inverse = INVERSE.get(opcode)
        if inverse is None or (far is not None and match.start() not in far):
            return match[0]
        serial += 1
        label = f".Lrecomp_branch_{serial}"
        return f"\t{inverse}\t{operands}{label}\n\tb\t{target}\n{label}:"

    return BRANCH.sub(expand, text)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("target", type=Path)
    parser.add_argument("--only-far", action="store_true")
    args = parser.parse_args()
    args.target.write_text(relax(args.source.read_text(encoding="utf-8"), only_far=args.only_far), encoding="utf-8")
