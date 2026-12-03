from pathlib import Path
import csv
import gzip
import json
import sys


def quantiles(values):
    values = sorted(values)
    return [values[(len(values) - 1) * q // 100] for q in (10, 50, 90)]


def case(row):
    return row["api"], row["state"], row["font"], row["input"], row["px"]


def main():
    rows = []
    for path in sys.argv[1:]:
        with gzip.open(path, "rt", encoding="utf8") as stream:
            rows.extend(json.loads(line) for line in stream)
    off = {}
    on = {"base": {}, "new": {}}
    fresh = {}
    for r in rows:
        if r["kind"] == "off":
            q = quantiles(r["ns_samples"])
            if q != r["ns_p10_p50_p90"] or len(r["ns_samples"]) != 41:
                raise ValueError(("OFF distribution", case(r)))
            off.setdefault((r["order"], case(r)), {})[r["version"]] = q
        elif r["kind"] == "on":
            on[r["version"]][case(r)] = r
        elif r["kind"] == "fresh":
            for field in ("first_ns", "second_ns"):
                fresh.setdefault((r["order"], r["px"], field), {}).setdefault(
                    r["version"], []).append(r[field])

    if len(on["base"]) != 150 or on["new"].keys() != on["base"].keys():
        raise ValueError("missing paired ON cases")
    for key, a in on["base"].items():
        b = on["new"][key]
        def work(r):
            return {stage: [v[0], *v[2:]] for stage, v in r["stages"].items()}
        if work(a) != work(b) or any(a[k] != b[k] for k in ("added", "pages", "upload_plans")):
            raise ValueError(("different work volumes", key))
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(["order", "api", "state", "font", "text", "px", "base_p10_ns", "base_p50_ns",
                  "base_p90_ns", "new_p10_ns", "new_p50_ns", "new_p90_ns", "draws", "radial_px",
                  "interpolations", "opaque_interpolations", "added", "plan_reuse"])
    for (order, key), versions in off.items():
        r = on["new"][key]
        def metric(name, index=0):
            return r["stages"].get(name, [0] * 6)[index]
        api, state, font, text, px = key
        out.writerow([order, api, state, Path(font).name, text.replace("\n", "\\n"), px,
                      *versions["base"], *versions["new"], metric("SingleGlyph"),
                      metric("RadialPixels", 2), metric("RadialInterpolated"), metric("RadialOpaque"),
                      r["added"], metric("PlanReuse")])
    for (order, px, field), versions in fresh.items():
        if any(len(v) != 41 for v in versions.values()):
            raise ValueError(("fresh processes", order, px))
        out.writerow([order, "DokuText::rasterizeLine", field, "NotoColorEmoji-Regular.ttf",
                      "😀🌈🍎🚀", px, *quantiles(versions["base"]), *quantiles(versions["new"]),
                      "", "", "", "", "", ""])


if __name__ == "__main__":
    main()
