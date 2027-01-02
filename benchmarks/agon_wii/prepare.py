"""Prepare a frozen North American Asciilands snapshot for both builds."""
import hashlib
import json
import math
from pathlib import Path
import sys

zone = "explore-p24-m20"
if len(sys.argv) != 2:
    raise SystemExit("usage: python3 prepare.py path/to/zone.json")
raw = Path(sys.argv[1]).read_bytes()
data = json.loads(raw)
rows = data["buildings"]
if not (data["ok"] is True and data["realm"] == "na" and data["zone_id"] == zone
        and isinstance(rows, list) and 0 < len(rows) == data["count"] <= 50000):
    raise ValueError("unexpected zone, count or realm")


def decimetres(value):
    if (type(value) not in (float, int) or not -3200 <= value <= 3200
            or not math.isfinite(value)):
        raise ValueError("invalid coordinate")
    return round(value * 10)


points = [(decimetres(b["x"]), decimetres(b["y"])) for b in rows]
digest = hashlib.sha256(raw).hexdigest()
metadata = dict(zone_id=zone, generated_ms=data["generated_ms"], source_sha256=digest,
                rows=len(rows), point_bytes=4 * len(rows), unique_xy=len(set(points)))
header = f'#define SOURCE_HASH "{digest}"\nstatic const int16_t pts[][2] = {{\n'
header += "".join("    {%d, %d},\n" % point for point in points) + "};\n"
Path("source/points.h").write_text(header, encoding="ascii")
print(json.dumps(metadata, indent=2))
