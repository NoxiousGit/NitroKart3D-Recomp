"""Check the lifted code before compiling a full-session Release."""

import argparse
import hashlib
from pathlib import Path
import re


# Pre-attestation IR already validated on the Galaxy and identified byte for byte.
LEGACY_IR = {
    "327e7bf0963a74302c7abbdcbe9599c42ccdf550c3c22263b98b9c09564f76ab",
    "24884583019ac5dd4da0577eb4de9434f9c3a09ca8c42422280d9c18c78b3bfd",
}
DISPATCH = ("resume_dispatch", "return_dispatch", "virtual_dispatch")
WIDTHS = (1, 2, 4, 8)
INDEXES = tuple(f"@{name}_index" for name in DISPATCH) + tuple(
    f"@guest_ro_index{width}" for width in WIDTHS
)


def check_release_ir(source):
    missing = [
        name for name in INDEXES
        if b"\n" + name.encode("ascii") + b" =" not in source
        or b"ptr " + name.encode("ascii") + b"," not in source
    ]
    if missing:
        raise ValueError("Release AOT missing dispatch or ROM indexes: " + ", ".join(missing))
    witness = re.search(rb"\A; nitro-aot local-ssa-elided-stores=([1-9][0-9]*)\r?\n", source)
    if witness:
        return f"local SSA eliminated {int(witness[1])} temporary stores"
    if hashlib.sha256(source).hexdigest() in LEGACY_IR:
        return "local SSA from a byte-identical validated legacy module"
    raise ValueError("Release AOT missing evidence of effective --local-ssa; regenerate the IR")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ir", type=Path)
    args = parser.parse_args()
    try:
        print(check_release_ir(args.ir.read_bytes()))
    except ValueError as error:
        parser.exit(1, f"{error}\n")
