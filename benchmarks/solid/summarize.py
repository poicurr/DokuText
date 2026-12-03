"""Summarize the two RasterBench JSONL streams (plain or gzip, in argv order)."""

import gzip
import json
import sys
from collections import defaultdict
from pathlib import Path

work = {}
times = defaultdict(list)
columns = ("full_ns", "linear_ns", "encode_ns", "table_full_ns",
           "grouped_full_ns", "paint_full_ns")
for arg in sys.argv[1:]:
    path = Path(arg)
    with (gzip.open if path.suffix == ".gz" else open)(path, "rt", encoding="utf-8-sig") as f:
        for line in f:
            row = json.loads(line)
            if "kind" not in row:
                continue
            key = row["case"], row["px"], row["order"]
            if row["kind"] == "work":
                assert key not in work
                work[key] = row
            else:
                assert row["rgba_mismatches"] == 0
                assert row["i"] == len(times[key])
                times[key].append(row)

print("case,px,order,stage,p10_us,p50_us,p90_us")
for case in ("fixture", "Noto"):
    for px in (32, 128):
        fwd = work[case, px, "forward"]
        rev = work[case, px, "reverse"]
        assert all(fwd[k] == rev[k] for k in fwd if k != "order")
        for order in ("forward", "reverse"):
            rows = times[case, px, order]
            assert len(rows) == 41
            for col in columns:
                ns = sorted(r[col] for r in rows)
                quantiles = ",".join(f"{ns[i] / 1000:.1f}" for i in (4, 20, 36))
                print(f"{case},{px},{order},{col},{quantiles}")
