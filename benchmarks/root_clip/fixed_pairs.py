"""Recompute fixed-binary pairs from process medians, with baseline columns first."""
import argparse
import csv
import gzip
import json
import sys
from pathlib import Path
from statistics import median


def read_runs(path):
    opener = gzip.open if path.suffix == ".gz" else open
    with opener(path, "rt", encoding="utf8") as f:
        return [json.loads(line) for line in f]


def case_medians(run):
    header, *cases = map(json.loads, run["stdout"])
    assert not header["probes"] and header["warmups"] == 3 and run["exit_code"] == 0
    values = {}
    for r in cases:
        key = (r["input"].replace("\n", "\\n"), r["px"], r["api"], r["state"])
        ns = r["ns_samples"]
        assert len(ns) == 41 and key not in values
        values[key] = median(ns)
        assert values[key] == r["ns_p10_p50_p90"][1]
    return values


def load_pairs(path):
    runs = read_runs(path)
    result = []
    assert runs and len(runs) % 2 == 0
    for first, second in zip(runs[::2], runs[1::2]):
        assert all(first[k] == second[k] for k in ("phase", "block", "pair", "order"))
        order = first["order"]
        assert first["version"] + second["version"] == order and [first["slot"], second["slot"]] == [0, 1]
        ref, cmp = (second, first) if order == "BA" else (first, second)
        a, b = case_medians(ref), case_medians(cmp)
        assert a.keys() == b.keys()
        for (text, px, api, state), ref_ns in a.items():
            cmp_ns = b[text, px, api, state]
            result.append(dict(phase=first["phase"], block=first["block"], pair=first["pair"], order=order,
                               reference_version=ref["version"], comparison_version=cmp["version"],
                               reference_pid=ref["pid"], comparison_pid=cmp["pid"], input=text,
                               px=px, api=api, state=state, reference_us=ref_ns / 1000,
                               comparison_us=cmp_ns / 1000, saved_us=(ref_ns-cmp_ns) / 1000,
                               reduction_pct=100 * (ref_ns-cmp_ns) / ref_ns))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    rows = load_pairs(args.log)
    out = csv.DictWriter(sys.stdout, rows[0], lineterminator="\n")
    out.writeheader()
    out.writerows(rows)
