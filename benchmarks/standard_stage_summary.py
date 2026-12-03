"""Recompute per-case API and stage distributions from --stage-samples JSONL."""
import csv
import gzip
import json
import sys
from pathlib import Path


def quantiles(values):
    if len(values) != 41:
        raise ValueError(f"expected 41 repetitions, found {len(values)}")
    values = sorted(values)
    return [values[i] for i in (4, 20, 36)]


def check_cache(cases):
    for text, unique, pages in (("GABHJLTU", 8, 2), ("LLLLLLLL", 1, 1),
                                ("DokuText", 8, 1), ("😀🌈🍎🚀", 4, 1)):
        for px in (32, 128):
            for paragraph in (False, True):
                mid = len(text) // 2
                shown = text[:mid] + "\n" + text[mid:] if paragraph else text
                method = "prepareText" if paragraph else "prepareLine"
                plan = cases[shown, px, "TextSystem::buildTextAtlasAppendPlan", "empty"]
                retained = plan["stages"]["PlanRetained"]
                assert plan["stages"]["SingleGlyph"][0] == retained[0] == unique
                assert retained[3] > 0 and plan["added"] == plan["pages"] == 0
                for state in ("empty", "registered", "after-plan"):
                    row = cases[shown, px, "TextSystem::" + method, state]
                    hit = state == "registered"
                    planned = state == "after-plan"
                    added = 0 if hit else unique
                    count = lambda stage: row["stages"].get(stage, [0])[0]
                    assert count("SingleGlyph") == (unique if state == "empty" else 0)
                    assert count("AtlasHit") == (len(text) if hit else 0)
                    assert count("AtlasMiss") == (0 if hit else len(text))
                    assert count("PlanReuse") == (unique if planned else 0)
                    if planned:
                        assert row["stages"]["PlanReuse"][3] == retained[3]
                    assert count("PendingReuse") == (0 if hit else len(text) - unique)
                    assert count("PageUpdateCopy") == count("Snapshot") == 0
                    assert count("AtlasCopy") == row["added"] == added
                    assert count("PageInit") == row["pages"] == row["upload_plans"] == (0 if hit else pages)
                for state in ("empty", "registered"):
                    row = cases[shown, px, "DokuText::" + method, state]
                    stages = row["stages"]
                    assert stages["SingleGlyph"][0] == unique
                    assert "PageUpdateCopy" not in stages
                    assert stages.get("Snapshot", [0, 0, 0, 0])[3] == (
                        pages * 4 * 1024**2 if paragraph else 0)
                    assert row["added"] == (unique if state == "empty" else 0)


def main(path):
    with (gzip.open if path.suffix == ".gz" else open)(path, "rt", encoding="utf-8-sig") as f:
        header, *rows = [json.loads(line) for line in f]
    assert header["probes"] and header["warmups"] == 3 and header["config"] == "Release"
    assert all("not_run" not in row for row in rows)
    cases = {(r["input"], r["px"], r["api"], r["state"]): r for r in rows if "api" in r}
    assert len(cases) == sum("api" in r for r in rows) == 150
    check_cache(cases)
    csvout = csv.writer(sys.stdout, lineterminator="\n")
    csvout.writerow(("input", "px", "api", "state", "stage", "calls", "pixels", "bytes",
                     "max_width", "max_height", "p10_us", "p50_us", "p90_us"))
    for key, r in cases.items():
        api = quantiles(r["ns_samples"])
        assert api == r["ns_p10_p50_p90"]
        key = (key[0].replace("\n", "\\n"), *key[1:])
        csvout.writerow((*key, "API", "", "", "", "", "", *(n / 1000 for n in api)))
        for stage, (calls, median, pixels, size, width, height, ns) in r["stages"].items():
            q = quantiles(ns)
            assert q[1] == median, (key, stage)
            csvout.writerow((*key, stage, calls, pixels, size, width, height, *(n / 1000 for n in q)))


if __name__ == "__main__":
    main(Path(sys.argv[1]))
