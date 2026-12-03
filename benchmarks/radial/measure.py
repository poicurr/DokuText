"""Run from the repository root with inherited single-CPU affinity."""
import argparse
import gzip
import json
import subprocess
from pathlib import Path

BASE = "e086da30d70b1cf59e254e9e5ff46d5f663f0f89"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build_root", type=Path, help="contains build-{base,new,base-on,new-on}/Release")
    p.add_argument("candidate", help="revision of the measured library")
    p.add_argument("cpu")
    p.add_argument("output", type=Path)
    p.add_argument("--repeat-off", action="store_true", help="additional OFF-only orders C/D")
    p.add_argument("--paired-32", action="store_true", help="twelve short interleaved 32px pairs")
    args = p.parse_args()

    def run(label, option, probes=False):
        folder = "build-" + label + ("-on" if probes else "")
        exe = args.build_root / folder / "Release/DokuTextRasterBench.exe"
        sha = BASE if label == "base" else args.candidate
        output = subprocess.check_output([exe, "41", sha, args.cpu, option], encoding="utf8")
        header, *rows = [json.loads(line) for line in output.splitlines()]
        if header["commit"] != sha or header["probes"] != probes or any("not_run" in row for row in rows):
            raise ValueError((label, header, "missing font or incorrect configuration"))
        return header, rows

    with gzip.open(args.output, "wt", encoding="utf8", newline="\n") as out:
        def save(row):
            out.write(json.dumps(row, ensure_ascii=False, separators=(",", ":")) + "\n")

        if args.paired_32:
            for j in range(12):
                labels = ["base", "new"] if j % 2 == 0 else ["new", "base"]
                order = f"E{j + 1:02}-" + ("AB" if j % 2 == 0 else "BA")
                for label in labels:
                    header, rows = run(label, "--samples-32")
                    save(dict(kind="run", order=order, version=label, **header))
                    if len(rows) != 36 or any(len(r["ns_samples"]) != 41 for r in rows):
                        raise ValueError("incomplete 32px pair")
                    for r in rows:
                        save(dict(kind="off", order=order, version=label, **r))
            return
        orders = ("C", "D") if args.repeat_off else ("A", "B")
        for order, labels in zip(orders, (["base", "new"], ["new", "base"])):
            for label in labels:
                header, rows = run(label, "--samples")
                save(dict(kind="run", order=order, version=label, **header))
                api = [r for r in rows if "api" in r]
                if len(api) != 150 or any(len(r["ns_samples"]) != 41 for r in api):
                    raise ValueError("incomplete benchmark run")
                for r in api:
                    save(dict(kind="off", order=order, version=label, **r))
            if args.repeat_off:
                continue
            # Each subprocess starts with a fresh local static. Shaping precedes
            # the first timed raster. Pass 1 repeats the raster on the same face.
            for px in (32, 128):
                for rep in range(41):
                    for label in labels:
                        _, rows = run(label, f"--first-radial-{px}")
                        if [r["pass"] for r in rows] != [0, 1]:
                            raise ValueError("missing fresh or second pass")
                        save(dict(kind="fresh", order=order, version=label, px=px, rep=rep,
                                  first_ns=rows[0]["ns"], second_ns=rows[1]["ns"]))
        if args.repeat_off:
            return
        for label in ("base", "new"):
            header, rows = run(label, "--samples", probes=True)
            save(dict(kind="run", order="ON", version=label, **header))
            for r in rows:
                if "api" in r:
                    save(dict(kind="on", version=label, **r))


if __name__ == "__main__":
    main()
