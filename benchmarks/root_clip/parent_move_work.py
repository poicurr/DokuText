"""Compare normal ON work with the archived root-clip-reuse baseline."""
import argparse
import gzip
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from standard_stage_summary import check_cache, quantiles

BASE = "88d6e94163c000214c4f395520f4c3647aaa46bb"
CANDIDATE = "ca93f78f76ade8b27b41b183cd1e0f2d8ba8c348"


def key(row):
    return row["input"], row["px"], row["api"], row["state"]


def read(path):
    with gzip.open(path, "rt", encoding="utf8") as stream:
        header, *rows = map(json.loads, stream)
    assert header["commit"] == CANDIDATE
    assert not any("not_run" in row for row in rows)
    return header, {key(r): r for r in rows if "api" in r}


def work(metric):
    return (metric[0], *metric[2:6])


def compare(base, candidate):
    assert base.keys() == candidate.keys()
    for k, before in base.items():
        after = candidate[k]
        assert all(before[f] == after[f] for f in (
            "added", "pages", "upload_plans", "font", "palette", "foreground")), k
        a, b = before["stages"], after["stages"]
        assert a.keys() == b.keys(), k
        for stage, metric in a.items():
            if stage == "ClipSave":
                continue
            assert work(metric) == work(b[stage]), (k, stage)
        if "ClipSave" not in a:
            continue
        saves, pixels, old_bytes, w, h = work(a["ClipSave"])
        moves = b.get("ClipChildReuse", [0])[0]
        copies = saves - moves
        # The renderer's dimensions are fixed within each glyph. The nested
        # combined buffer has the same size as its saved parent's coverage.
        copy_bytes = b.get("ClipMultiply", [0] * 4)[3]
        restored = b.get("ClipRestore", [0])[0]
        assert work(b["ClipSave"]) == (saves, pixels, copy_bytes, w, h), k
        assert old_bytes == pixels and copy_bytes <= old_bytes, k
        assert copies == b.get("ClipMultiply", [0])[0] and restored == saves, k


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path, help="previous root-clip-windows-x64.jsonl.gz")
    parser.add_argument("candidate", type=Path, help="candidate --stage-samples capture")
    parser.add_argument("depth", type=Path, help="candidate --clip-depth capture")
    args = parser.parse_args()
    with gzip.open(args.archive, "rt", encoding="utf8") as stream:
        runs = {r["run"]: r for r in map(json.loads, stream)}
    for suite, path, count in (("on", args.candidate, 150), ("depth", args.depth, 4)):
        saved = runs["new-" + suite]
        assert saved["header"]["commit"] == BASE
        header, after = read(path)
        assert {**saved["header"], "commit": CANDIDATE} == header
        before = {key(r): r for r in saved["cases"]}
        assert len(before) == len(after) == count
        compare(before, after)
        if suite == "on":
            for cases in (before, after):
                check_cache(cases)
        target = ("😀🌈🍎🚀" if suite == "on" else "AF", 128,
                  "DokuText::rasterizeLine", "shaped")
        old, new = before[target]["stages"], after[target]["stages"]
        saves, area, size, _, _ = work(new["ClipSave"])
        moves = new["ClipChildReuse"][0]
        assert (saves, new["ClipRestore"][0], moves, saves-moves, area, size) == (
            (48, 48, 48, 0, 1000848, 0) if suite == "on" else (3, 3, 2, 1, 17787, 5929))
        if suite == "depth":
            assert work(new["ClipMultiply"])[:3] == (1, 520, 5929)
        times = lambda metric: [x / 1000 for x in quantiles(metric[6])]
        print(f"{suite}: {count} cases matched; saves={saves}, moves={moves}, "
              f"copies={saves-moves}, area={area}, bytes={old['ClipSave'][3]}->{size}, "
              f"ClipSave p10/p50/p90 us {times(old['ClipSave'])}->{times(new['ClipSave'])}")
