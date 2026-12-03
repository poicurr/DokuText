"""Run in the repository root, pinned to a single logical CPU (see report)."""
import argparse
import gzip
import json
import subprocess
from pathlib import Path

BASE = "0babfe7197e8892f70b942c7073ecf6311753591"
CANDIDATE = "780dd15f9b8b040c37d6a6dad63d1dd0ba2806d3"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_root", type=Path)
    parser.add_argument("cpu")
    parser.add_argument("output", type=Path)
    parser.add_argument("--controls", action="store_true",
                        help="recheck controls using the same OFF executable and case order")
    args = parser.parse_args()

    def bench(version, mode, probes=False):
        config = "ON" if probes else "OFF"
        folder = args.build_root / f"{version}-{config}"
        if not probes:
            folder /= "dokutext"
        exe = folder / "Release/DokuTextRasterBench.exe"
        sha = BASE if version == "base" else CANDIDATE
        n = 3 if probes else 41
        text = subprocess.check_output([exe, str(n), sha, args.cpu, mode], encoding="utf8")
        header, *rows = [json.loads(line) for line in text.splitlines()]
        if header["commit"] != sha or header["probes"] != probes or any("not_run" in r for r in rows):
            raise ValueError((header, version, mode))
        return header, rows

    with gzip.open(args.output, "wt", encoding="utf8", newline="\n") as output:
        def save(**row):
            output.write(json.dumps(row, separators=(",", ":"), ensure_ascii=False) + "\n")

        for pair in range(8 if args.controls else 14):
            order = f"{pair + 1:02}-" + ("BA" if pair % 2 else "AB")
            versions = ("new", "base") if pair % 2 else ("base", "new")
            for version in versions:
                mode = "--solid-apis" if args.controls or pair < 2 else "--solid-noto"
                header, rows = bench(version, mode)
                if len(rows) != (24 if mode == "--solid-apis" else 6):
                    raise ValueError("incomplete OFF suite")
                save(kind="run", order=order, version=version, mode=mode, **header)
                for row in rows:
                    if args.controls and row["font"].startswith("fonts/Noto"):
                        continue
                    if len(row["ns_samples"]) != 41:
                        raise ValueError("missing OFF trials")
                    save(kind="off", order=order, version=version, **row)

        if args.controls:
            return
        for order, versions in (("AB", ("base", "new")), ("BA", ("new", "base"))):
            for px in (32, 128):
                for trial in range(41):
                    for version in versions:
                        _, rows = bench(version, f"--first-solid-{px}")
                        if [r["pass"] for r in rows] != [0, 1]:
                            raise ValueError("missing new-process raster")
                        save(kind="fresh-h", order=order, version=version, px=px, trial=trial,
                             first_ns=rows[0]["ns"], second_ns=rows[1]["ns"])

        for version in ("base", "new"):
            header, rows = bench(version, "--samples", True)
            save(kind="run", order="ON", version=version, mode="--samples", **header)
            api = [r for r in rows if "api" in r]
            if len(api) != 150:
                raise ValueError("incomplete ON suite")
            for row in api:
                save(kind="on", version=version, **row)


if __name__ == "__main__":
    main()
