"""Build the historical sampler tables from a local texture classification."""
import json
import sys
from pathlib import Path


def table(name, offsets):
    values = sorted(set(offsets))
    if len(values) > 512 or any(type(v) is not int or not 0 < v < 2**32 for v in values):
        raise ValueError("Invalid texture offsets")
    return (f"static const uint32_t hd_{name}_offsets[] = {{0u,\r\n"
            + "".join(f"    {value}u,\r\n" for value in values) + "};\r\n")


if __name__ == "__main__":
    manifest = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8-sig"))
    world = [row["offset"] for row in manifest["included"] if row.get("classification") == "world-opaque"
             and (row.get("resource") or "").startswith("data/textures/world/")]
    cutout = [row["offset"] for row in manifest["excluded"] if row.get("classification") == "transparent"
              and row.get("resource") == "data/textures/world/plant3.png"]
    with Path(sys.argv[2]).open("xb") as output:
        output.write((table("world", world) + table("cutout", cutout)).encode("ascii"))
