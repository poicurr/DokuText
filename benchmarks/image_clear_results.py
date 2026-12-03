"""Pack RasterBench runs, validate the split and normal probes, and export distributions."""
import argparse
import csv
import gzip
import json
import sys
from pathlib import Path
from statistics import median

from standard_stage_summary import check_cache, quantiles

BASE = "c7b43cafb348d37020181e163961a9e278dca0d7"
CANDIDATE = "ac62aa3849ca37bc925a87316d8f9019f8266897"
PARENTS = ("RootImage", "GroupInit", "CompositeInit")
CHILDREN = tuple(p + op for p in PARENTS for op in ("Resize", "Clear"))


def case_key(row):
    return row["input"], row["px"], row["api"], row["state"]


def pack(directory, dest):
    files = ["diag-on", "base-on", "new-on", "off-0-AB-0", "off-0-AB-1",
             "off-0-BA-0", "off-0-BA-1"]
    for block in range(1, 9):
        orders = ("AB", "AA", "BA", "BB")
        for order in orders if block % 2 else reversed(orders):
            files.extend(f"off-{block}-{order}-{slot}" for slot in range(2))
    with gzip.open(dest, "wt", encoding="utf8", newline="\n") as output:
        for name in files:
            lines = (directory / (name + ".jsonl")).read_text(encoding="utf-8-sig").splitlines()
            header, *rows = map(json.loads, lines)
            on = name.endswith("-on")
            version_b = name == "new-on" if on else name.split("-")[2][int(name[-1])] == "B"
            assert header["commit"] == (CANDIDATE if version_b else BASE)
            assert header["probes"] == on and header["warmups"] == 3
            assert all("not_run" not in r for r in rows)
            cases = [r for r in rows if "api" in r]
            assert len(cases) == len({case_key(r) for r in cases}) == (150 if on else 24)
            for r in cases:
                assert quantiles(r["ns_samples"]) == r["ns_p10_p50_p90"]
                for stage, v in r.get("stages", {}).items():
                    assert v[1] == quantiles(v[6])[1]
                    if stage not in PARENTS + CHILDREN:
                        del v[6:]  # Preserve work counts and median for the other stages.
            output.write(json.dumps(dict(run=name, header=header, cases=cases),
                                    ensure_ascii=False, separators=(",", ":")) + "\n")


def check_work(runs):
    split, base, new = (runs[n + "-on"] for n in ("diag", "base", "new"))
    for cases in (split, base, new):
        check_cache(cases)
    assert base.keys() == new.keys() == split.keys() and len(base) == 150
    count = 0
    for key, row in base.items():
        stages = row["stages"]
        for cases in (new, split):
            other = cases[key]
            for field in ("font", "palette", "foreground", "added", "pages", "upload_plans"):
                assert row[field] == other[field], (key, field)
            assert set(stages) == set(other["stages"]).difference(CHILDREN)
            for stage, a in stages.items():
                b = other["stages"][stage]
                assert a[0] == b[0] and a[2:6] == b[2:6], (key, stage)
        assert not set(CHILDREN).intersection(stages.keys() | new[key]["stages"].keys())
        diag = split[key]["stages"]
        for p in PARENTS:
            for child in (p + "Resize", p + "Clear"):
                assert (p in diag) == (child in diag)
                if p in diag:
                    assert diag[p][0] == diag[child][0] and diag[p][2:6] == diag[child][2:6]
        count += len(stages)
    print(f"150 matching normal ON cases, {count} stage work records; split work matched", file=sys.stderr)


def distributions(runs, out):
    out.writerow(("run", "input", "px", "api", "state", "stage", "calls", "logical_B",
                  "p10_us", "p50_us", "p90_us"))
    for name, cases in runs.items():
        for key, row in cases.items():
            prefix = (name, key[0].replace("\n", "\\n"), *key[1:])
            samples = row["ns_samples"]
            assert quantiles(samples) == row["ns_p10_p50_p90"]
            out.writerow((*prefix, "API", "", "", *(v / 1000 for v in quantiles(samples))))
            if "stages" in row:
                names = PARENTS + CHILDREN if name == "diag-on" else PARENTS
                for stage in names:
                    m = row["stages"].get(stage)
                    calls, size, q = (m[0], m[3], quantiles(m[6])) if m else (0, 0, [0, 0, 0])
                    out.writerow((*prefix, stage, calls, size, *(v / 1000 for v in q)))


def pairs(runs, out):
    out.writerow(("input", "px", "api", "state", "order", "pairs",
                  "median_reduction_or_absolute_drift_pct", "candidate_faster"))
    for key in runs["off-0-AB-0"]:
        for order in ("AB", "BA", "AA", "BB"):
            changes = []
            for block in range(1, 9):
                a, b = [runs[f"off-{block}-{order}-{slot}"][key]["ns_p10_p50_p90"][1]
                        for slot in range(2)]
                if order == "BA":
                    a, b = b, a
                delta = 100 * (1 - b / a)
                changes.append(abs(delta) if order[0] == order[1] else delta)
            wins = sum(d > 0 for d in changes) if order[0] != order[1] else ""
            out.writerow((key[0].replace("\n", "\\n"), *key[1:], order, len(changes),
                          round(median(changes), 3), wins))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--pack", type=Path, metavar="BENCH_OUTPUT_DIRECTORY")
    parser.add_argument("--pairs", action="store_true")
    args = parser.parse_args()
    if args.pack:
        pack(args.pack, args.log)
    with gzip.open(args.log, "rt", encoding="utf8") as src:
        runs = {r["run"]: {case_key(c): c for c in r["cases"]} for r in map(json.loads, src)}
    check_work(runs)
    (pairs if args.pairs else distributions)(runs, csv.writer(sys.stdout, lineterminator="\n"))
