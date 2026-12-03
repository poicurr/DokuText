"""Compare the complete ordered binary captures produced by parity.cpp."""
from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--radial", action="store_true", help="compare the mixed-alpha radial suite")
    parser.add_argument("--clusters", action="store_true", help="compare the cluster image suite")
    parser.add_argument("--solid", action="store_true", help="compare layered foreground solids")
    args = parser.parse_args()
    expected = {
        f"{name}-{size}.bin"
        for name in ("clip", "colr", "mixed", "repeat", "inter", "noto")
        for size in ((32, 100, 101, 128) if name in ("clip", "colr") else (32, 128))
    }
    if args.radial:
        expected = {f"radial-{alpha}-{px}.bin" for alpha in (0, 128, 254, 255) for px in (32, 101, 128)}
    if args.clusters:
        expected = {f"{name}-{px}.bin" for name in ("positioned", "coverage") for px in (32, 128)}
    if args.solid:
        expected = {f"solid-{alpha}-101.bin" for alpha in (0, 128, 255)}
    for directory in (args.reference, args.candidate):
        actual = {p.name for p in directory.glob("*.bin")}
        if actual != expected:
            raise SystemExit(f"{directory}: missing {expected - actual}, extra {actual - expected}")
    digest = sha256()
    size = 0
    for name in sorted(expected):
        data = (args.reference / name).read_bytes()
        other = (args.candidate / name).read_bytes()
        if data != other:
            offset = next((i for i, (a, b) in enumerate(zip(data, other)) if a != b),
                          min(len(data), len(other)))
            raise SystemExit(f"{name}: first difference at byte {offset}")
        digest.update(data)
        size += len(data)
    print(f"{len(expected)} files, {size} bytes identical, SHA-256 {digest.hexdigest()}")


if __name__ == "__main__":
    main()
