"""Pack RasterBench outputs, verify work parity, or export per-run quantiles."""
import argparse
import csv
import gzip
import json
import sys
from pathlib import Path

from standard_stage_summary import check_cache, quantiles

BASE = "e4c6051bb4b89baae61d6ef24e29068ac61b2738"
NEW = "c56e941a1e7a0c89a2dd66fbb91d250a0e2b7547"


def pack(directory, output):
    def read(name, suite, batch, order, slot, version):
        lines = (directory / f"{name}.jsonl").read_text(encoding="utf-8-sig").splitlines()
        header, *rows = map(json.loads, lines)
        assert header["commit"] == (BASE if version == "A" else NEW)
        assert header["probes"] == (suite == "on") and header["warmups"] == 3
        assert not any("not_run" in row for row in rows)
        cases = [r for r in rows if "api" in r]
        assert len(cases) == {"all": 24, "noto": 6, "on": 150}[suite]
        for r in cases:
            assert r["ns_p10_p50_p90"] == quantiles(r["ns_samples"])
            for stage, values in r.get("stages", {}).items():
                assert quantiles(values[6])[1] == values[1]
                if stage != "MaskCopy":
                    del values[6:]  # Keep all work counts and medians.
        return dict(suite=suite, batch=batch, order=order, slot=slot, version=version,
                    header=header, cases=cases)

    def runs():
        for batch in range(1, 15):
            order = "AB" if batch % 2 else "BA"
            for slot, v in enumerate(order):
                folder = "base" if v == "A" else "new"
                yield read(f"off-{batch}-{folder}", "all", batch, order, slot, v)
        for v, folder in (("A", "base"), ("B", "new")):
            yield read(f"on-{folder}", "on", 1, "AB", int(v == "B"), v)
        for block in range(1, 7):
            orders = ("AB", "AA", "BA", "BB")
            for order in orders if block % 2 else reversed(orders):
                for slot, v in enumerate(order):
                    yield read(f"matched-{block}-{order}-{slot}", "noto", block, order, slot, v)

    with gzip.open(output, "wt", encoding="utf8", newline="\n") as dest:
        for run in runs():
            dest.write(json.dumps(run, ensure_ascii=False, separators=(",", ":")) + "\n")


def summarize(path):
    with gzip.open(path, "rt", encoding="utf8") as src:
        runs = [json.loads(line) for line in src]
    observations = []
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(("suite", "batch", "order", "slot", "version", "input", "px", "api",
                  "state", "interval", "p10_us", "p50_us", "p90_us"))
    for run in runs:
        cases = {(r["input"], r["px"], r["api"], r["state"]): r for r in run["cases"]}
        assert len(cases) == len(run["cases"])
        if run["suite"] == "on":
            assert len(cases) == 150
            check_cache(cases)
            observations.append(cases)
        for k, r in cases.items():
            prefix = [run[n] for n in ("suite", "batch", "order", "slot", "version")]
            prefix.extend((k[0].replace("\n", "\\n"), *k[1:]))
            q = quantiles(r["ns_samples"])
            assert q == r["ns_p10_p50_p90"]
            out.writerow((*prefix, "API", *(n / 1000 for n in q)))
            if "MaskCopy" in r.get("stages", {}):
                metric = r["stages"]["MaskCopy"]
                q = quantiles(metric[6])
                assert metric[1] == q[1]
                out.writerow((*prefix, "MaskCopy", *(n / 1000 for n in q)))

    base, new = observations
    assert base.keys() == new.keys()
    count = 0
    for k, a in base.items():
        b = new[k]
        assert all(a[f] == b[f] for f in ("added", "pages", "upload_plans", "font", "foreground", "palette"))
        assert a["stages"].keys() == b["stages"].keys()
        for name, x in a["stages"].items():
            y = b["stages"][name]
            assert x[0] == y[0] and x[2:6] == y[2:6], (k, name)
            count += 1
    print(f"{len(base)} matching ON cases, {count} matching stage work records", file=sys.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--pack", type=Path, metavar="RASTERBENCH_OUTPUT_DIRECTORY")
    args = parser.parse_args()
    if args.pack:
        pack(args.pack, args.log)
    summarize(args.log)
