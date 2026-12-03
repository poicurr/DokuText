"""Check input/ON parity, print per-process p10/p50/p90 in microseconds."""
import csv
import gzip
import json
import sys
from collections import defaultdict


def quantiles(ns):
    ns = sorted(ns)
    assert len(ns) == 41
    return [ns[i] for i in (4, 20, 36)]


def summarize(path):
    with gzip.open(path, "rt", encoding="utf8") as f:
        rows = [json.loads(line) for line in f]
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(("kind", "order", "version", "input", "px", "api", "p10_us", "p50_us", "p90_us"))
    on = defaultdict(dict)
    fresh = defaultdict(list)
    suites = defaultdict(set)
    for r in rows:
        if r["kind"] == "off":
            order, version = r["order"], r["version"]
            key = r["input"], r["px"], r["api"]
            assert key not in suites[order, version]
            suites[order, version].add(key)
            ns = quantiles(r["ns_samples"])
            assert ns == r["ns_p10_p50_p90"]
            out.writerow(("off", order, version, *key, *(x / 1000 for x in ns)))
        elif r["kind"] == "fresh-h":
            for field in ("first_ns", "second_ns"):
                values = fresh[r["order"], r["version"], "h", r["px"], field]
                assert len(values) == r["trial"]
                values.append(r[field])
        elif r["kind"] == "on":
            key = r["input"], r["px"], r["api"], r["state"]
            assert key not in on[r["version"]]
            on[r["version"]][key] = r
    if not fresh:
        assert len(suites) == 16 and not on
        for (order, _), keys in suites.items():
            assert len(keys) == 18 and keys == suites[order, "base"] == suites[order, "new"]
        return
    assert len(suites) == 28 and len(fresh) == 16
    for (order, _), keys in suites.items():
        assert keys == suites[order, "base"] == suites[order, "new"]
        assert len(keys) == (24 if int(order[:2]) <= 2 else 6)
    for key, values in fresh.items():
        out.writerow(("fresh", *key, *(x / 1000 for x in quantiles(values))))
    assert len(on["base"]) == 150 and on["base"].keys() == on["new"].keys()
    for key, a in on["base"].items():
        b = on["new"][key]
        for field in ("font", "palette", "foreground", "added", "pages", "upload_plans"):
            assert a[field] == b[field], (key, field)
        old, new = a["stages"], b["stages"]
        assert new.get("SolidSourceDecode", [0])[0] == 3 * old.get("SolidPixels", [0])[0], key
        for stage in (old.keys() | new.keys()) - {"SolidSourceDecode"}:
            x, y = old[stage], new[stage]
            assert x[0] == y[0] and x[2:] == y[2:], (key, stage)
        count = lambda name: new.get(name, [0])[0]
        scanned = new.get("SolidPixels", [0, 0, 0])[2]
        assert scanned == sum(map(count, ("SolidUncovered", "SolidZero", "SolidDstClear",
                                         "SolidOpaque", "SolidMixed"))), key
        assert count("SolidChannels") <= 3 * count("SolidMixed"), key


if __name__ == "__main__":
    summarize(sys.argv[1])
