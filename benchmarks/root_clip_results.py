"""Validate root/nested mask work and export the measured distributions."""
import argparse
import csv
import gzip
import json
import sys
from pathlib import Path
from statistics import median

from image_clear_results import case_key
from standard_stage_summary import check_cache, quantiles

BASE = "7c3ef90599067e4107fe788c262af08c3775c9ba"
NEW = "88d6e94163c000214c4f395520f4c3647aaa46bb"
SPLIT = tuple(level + op for level in ("RootClip", "NestedClip")
              for op in ("Init", "Product", "Empty"))
CLIP = ("ClipMultiply", "ClipChildReuse", "ClipRestore", "ClipSave")
ZERO = (0,) * 6


def read_raw(path):
    header, *rows = map(json.loads, path.read_text(encoding="utf-8-sig").splitlines())
    assert not any("not_run" in r for r in rows)
    cases = [r for r in rows if "api" in r]
    assert len({case_key(r) for r in cases}) == len(cases)
    name = path.stem
    if name.startswith(("off-", "noto-")):
        version = name.split("-")[2][int(name[-1])]
        assert len(cases) == (6 if name.startswith("noto-") else 24) and not header["probes"]
    else:
        version = "B" if name.startswith("new-") else "A"
        assert len(cases) == (4 if name.endswith("-depth") else 150) and header["probes"]
    assert header["commit"] == (BASE if version == "A" else NEW)
    assert header["warmups"] == 3 and header["config"] == "Release"
    for r in cases:
        assert quantiles(r["ns_samples"]) == r["ns_p10_p50_p90"]
        for stage, v in r.get("stages", {}).items():
            assert v[1] == quantiles(v[6])[1]
            if stage not in SPLIT + CLIP:
                del v[6:]  # For the other stages keep all work counts and the median.
    return dict(run=name, header=header, cases=cases)


def pack(directory, destination):
    names = [v + "-" + suite for suite in ("on", "depth") for v in ("diag", "base", "new")]
    for cohort, start in (("off", 0), ("noto", 1)):
        for block in range(start, 9):
            orders = ("AB", "BA") if block == 0 else ("AB", "AA", "BA", "BB")
            for order in reversed(orders) if block and not block % 2 else orders:
                names.extend(f"{cohort}-{block}-{order}-{slot}" for slot in range(2))
    with gzip.open(destination, "wt", encoding="utf8", newline="\n") as out:
        for name in names:
            run = read_raw(directory / (name + ".jsonl"))
            out.write(json.dumps(run, ensure_ascii=False, separators=(",", ":")) + "\n")


def work(cases, key):
    base, diag, candidate = (r[key] for r in cases)
    for field in ("added", "pages", "upload_plans", "font", "palette", "foreground"):
        assert base[field] == diag[field] == candidate[field], (key, field)
    a, d, b = (r["stages"] for r in (base, diag, candidate))
    def unchanged(m):
        return (m[0], *m[2:6])
    assert a.keys() == d.keys() - set(SPLIT + ("ClipRestore",)), key
    assert a.keys() - {"ClipMultiply"} == b.keys() - {"ClipMultiply", "ClipChildReuse", "ClipRestore"}, key
    for name, m in a.items():
        assert unchanged(m) == unchanged(d[name]), (key, name)
        if name != "ClipMultiply":
            assert unchanged(m) == unchanged(b[name]), (key, name)
    ri, ni, rp, np = (d.get(name, ZERO) for name in
                      ("RootClipInit", "NestedClipInit", "RootClipProduct", "NestedClipProduct"))
    before, after = (s.get("ClipMultiply", ZERO) for s in (a, b))
    assert ri[0] == rp[0] == b.get("ClipChildReuse", ZERO)[0], key
    assert ni[0] == np[0] == after[0], key
    assert before[0] == ri[0] + ni[0] == a.get("ClipSave", ZERO)[0], key
    assert before[3] == ri[3] + ni[3] and after[3] == ni[3], key
    assert before[2] == rp[2] + np[2] and after[2] == np[2], key
    assert tuple(after[4:6]) == tuple(np[4:6]), key
    assert b.get("ClipRestore", ZERO)[0] == d.get("ClipRestore", ZERO)[0], key
    for name, init in (("RootClipEmpty", ri), ("NestedClipEmpty", ni)):
        assert d.get(name, ZERO)[0] <= init[0], key


def validate(runs):
    for suite in ("on", "depth"):
        cases = [runs[v + "-" + suite] for v in ("base", "diag", "new")]
        assert cases[0].keys() == cases[1].keys() == cases[2].keys()
        for key in cases[0]:
            work(cases, key)
        if suite == "on":
            for group in cases:
                check_cache(group)
        else:
            for r in cases[1].values():
                s = r["stages"]
                assert s["RootClipEmpty"][0] == s["NestedClipProduct"][0] == 1
                assert s["NestedClipProduct"][2] > 0
        print(f"{len(cases[0])} {suite} cases matched", file=sys.stderr)


def distributions(runs, out):
    out.writerow(("run", "input", "px", "api", "state", "stage", "calls", "pixels",
                  "logical_B", "p10_us", "p50_us", "p90_us"))
    for name, cases in runs.items():
        for key, r in cases.items():
            prefix = (name, key[0].replace("\n", "\\n"), *key[1:])
            q = quantiles(r["ns_samples"])
            assert q == r["ns_p10_p50_p90"]
            out.writerow((*prefix, "API", "", "", "", *(x / 1000 for x in q)))
            if "stages" not in r:
                continue
            names = ("ClipMultiply", "ClipSave")
            if name.startswith("diag"):
                names += SPLIT + ("ClipRestore",)
            elif name.startswith("new"):
                names += ("ClipChildReuse", "ClipRestore")
            for stage in names:
                m = r["stages"].get(stage)
                q = quantiles(m[6]) if m else [0, 0, 0]
                calls, _, pixels, size, *_ = m or ZERO
                out.writerow((*prefix, stage, calls, pixels, size, *(x / 1000 for x in q)))


def pairs(runs, out):
    out.writerow(("cohort", "input", "px", "api", "state", "order", "pairs",
                  "median_reduction_or_absolute_drift_pct", "candidate_faster"))
    for cohort in ("off", "noto"):
        for key in runs[f"{cohort}-1-AB-0"]:
            for order in ("AB", "BA", "AA", "BB"):
                changes = []
                same = order[0] == order[1]
                for block in range(1, 9):
                    a, b = [runs[f"{cohort}-{block}-{order}-{slot}"][key]["ns_p10_p50_p90"][1]
                            for slot in range(2)]
                    if order == "BA":
                        a, b = b, a
                    change = 100 * (1 - b / a)
                    changes.append(abs(change) if same else change)
                out.writerow((cohort, key[0].replace("\n", "\\n"), *key[1:], order, len(changes),
                              round(median(changes), 3), "" if same else sum(x > 0 for x in changes)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--pack", type=Path, metavar="RAW_DIRECTORY")
    parser.add_argument("--pairs", action="store_true")
    args = parser.parse_args()
    if args.pack:
        pack(args.pack, args.log)
    with gzip.open(args.log, "rt", encoding="utf8") as f:
        runs = {r["run"]: {case_key(c): c for c in r["cases"]} for r in map(json.loads, f)}
    validate(runs)
    (pairs if args.pairs else distributions)(runs, csv.writer(sys.stdout, lineterminator="\n"))
