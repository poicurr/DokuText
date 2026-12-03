"""Recompute single-glyph cluster API distributions and verify the ON work."""
import csv
import gzip
import json
import sys


def quantiles(values):
    values = sorted(values)
    if len(values) != 41:
        raise ValueError("expected 41 iterations")
    return [values[(len(values) - 1) * q // 100] for q in (10, 50, 90)]


def key(row):
    return row["api"], row["state"], row["font"], row["input"], row["px"]


def main():
    with gzip.open(sys.argv[1], "rt", encoding="utf8") as f:
        runs = {}
        for line in f:
            row = json.loads(line)
            if "not_run" in row:
                raise ValueError(("missing font", row))
            if "api" not in row:
                continue
            if quantiles(row["ns_samples"]) != row["ns_p10_p50_p90"]:
                raise ValueError(("quantiles", key(row)))
            cases = runs.setdefault((row["batch"], row["version"]), {})
            if key(row) in cases:
                raise ValueError(("duplicate case", key(row)))
            cases[key(row)] = row

    reference = runs["ON", "base"]
    if len(reference) != 150:
        raise ValueError("missing reference cases")
    for batch in ("A", "B", "C", "D", "ON"):
        for ver in ("base", "new"):
            if runs[batch, ver].keys() != reference.keys():
                raise ValueError(("missing cases", batch, ver))

    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(["batch", "api", "state", "font", "text", "px",
                  "base_p10_ns", "base_p50_ns", "base_p90_ns", "new_p10_ns", "new_p50_ns",
                  "new_p90_ns", "draws", "glyph_hit", "plan_reuse", "added", "base_init_bytes",
                  "base_blit_px", "new_init_bytes", "new_blit_px", "copy_calls", "copy_bytes",
                  "normalize_px", "base_init_ns", "base_blit_ns", "copy_ns", "normalize_ns"])
    for case, base in reference.items():
        new = runs["ON", "new"][case]
        a, b = base["stages"], new["stages"]
        def stage(stages, name):
            return stages.get(name, (0,) * 6)
        def work(metric):
            return (metric[0], *metric[2:])
        names = a.keys() | b.keys()
        replaced = {"ClusterInit", "ClusterBlit", "ClusterCopy", "ClusterNormalize"}
        for name in names - replaced:
            if work(stage(a, name)) != work(stage(b, name)):
                raise ValueError(("work changed", case, name))
        init, blit = stage(a, "ClusterInit"), stage(a, "ClusterBlit")
        copy, normalize = stage(b, "ClusterCopy"), stage(b, "ClusterNormalize")
        # All normal benchmark inputs have nonempty, one-glyph clusters.
        if (work(init) != work(copy) or work(blit) != work(normalize)
                or stage(b, "ClusterInit")[0] or stage(b, "ClusterBlit")[0]):
            raise ValueError(("cluster work", case))
        api, state, font, text, px = case
        for batch in ("A", "B", "C", "D"):
            pair = [runs[batch, ver][case] for ver in ("base", "new")]
            for row in [*pair, new]:
                if any(row[k] != base[k] for k in ("added", "pages", "upload_plans")):
                    raise ValueError(("atlas work", batch, case))
            out.writerow([batch, api, state, font, text.replace("\n", "\\n"), px,
                          *pair[0]["ns_p10_p50_p90"], *pair[1]["ns_p10_p50_p90"],
                          stage(b, "SingleGlyph")[0], stage(b, "GlyphHit")[0],
                          stage(b, "PlanReuse")[0], new["added"], init[3], blit[2],
                          stage(b, "ClusterInit")[3], stage(b, "ClusterBlit")[2], copy[0],
                          copy[3], normalize[2], init[1], blit[1], copy[1], normalize[1]])


if __name__ == "__main__":
    main()
