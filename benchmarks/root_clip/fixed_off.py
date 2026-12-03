"""Measure the two archived Windows x64 Release executables without rebuilding them."""
import argparse
import ctypes as ct
import hashlib
import json
import os
import platform
import subprocess
import uuid
from datetime import datetime, timezone
from pathlib import Path
from time import perf_counter_ns

VERSIONS = {
    "A": ("base", "7c3ef90599067e4107fe788c262af08c3775c9ba",
          "496711689ddfba41d89d323ecb1b314ea4596abd321684d1040c753b7a11a5d4"),
    "B": ("new", "88d6e94163c000214c4f395520f4c3647aaa46bb",
          "32351a10f6152bc95c486cebe3182fc529b24655605957a83b3951608e80c250"),
}
CPU = "AMD Ryzen 5 3600 6-Core Processor"
CORE = 2
FONTS = ("tests/fixtures/colr.ttf", "fonts/Inter/static/Inter_18pt-Regular.ttf",
         "fonts/Noto_Color_Emoji/NotoColorEmoji-Regular.ttf")
PILOT = [["AA", "BB"], ["AA", "BB"]]
ODD = ["AB", "AA", "BA", "BB"]
MAIN = [ODD, ODD[::-1], ODD, ODD[::-1]]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, obj):
    with path.open("x", encoding="utf8", newline="\n") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
        f.write("\n")


def executable(version):
    location = Path(VERSIONS[version][0])
    if location.suffix.lower() == ".exe":
        return location
    return (Path("build/root-clip") / (location.name + "-OFF") / "dokutext/Release"
            / "DokuTextRasterBench.exe")


def files():
    result = {p: sha(Path(p)) for p in FONTS}
    for v, (_, _, expected) in VERSIONS.items():
        exe = executable(v)
        for path in [exe, exe.with_name("DokuText.lib"), *sorted(exe.parent.glob("*.dll"))]:
            result[path.as_posix()] = sha(path)
        if result[exe.as_posix()] != expected:
            raise ValueError(f"{v} executable SHA-256 differs from the archived binary")
    return result


def utc(ticks):
    return datetime.fromtimestamp((ticks - 116444736000000000) / 1e7, timezone.utc).isoformat()


# Query cumulative CPU times at process boundaries. Kernel time includes idle time.
class CpuTimes(ct.Structure):
    _fields_ = [(k, ct.c_int64) for k in ("idle", "kernel", "user", "dpc", "interrupt")] + [
        ("interrupt_count", ct.c_ulong)]


def cpu_sample():
    buf = (CpuTimes * os.cpu_count())()
    used = ct.c_ulong()
    status = ct.windll.ntdll.NtQuerySystemInformation(8, buf, ct.sizeof(buf), ct.byref(used))
    if status or used.value != ct.sizeof(buf):
        raise OSError(f"per-processor CPU query {status}, {used.value} bytes")
    ticks = [(x.kernel + x.user - x.idle, x.kernel + x.user) for x in buf]
    return {"logical_cpu": ticks[CORE], "host": list(map(sum, zip(*ticks)))}


def power():
    guid_ptr = ct.c_void_p()
    api = ct.windll.powrprof
    if api.PowerGetActiveScheme(None, ct.byref(guid_ptr)):
        raise OSError("PowerGetActiveScheme")
    try:
        scheme = str(uuid.UUID(bytes_le=ct.string_at(guid_ptr, 16)))
        status = (ct.c_ubyte * 12)()
        if not ct.windll.kernel32.GetSystemPowerStatus(status):
            raise ct.WinError()
        result = {"scheme": scheme, "ac_line_status": status[0]}
        group = uuid.UUID("54533251-82be-4824-96c1-47b60b740d00").bytes_le
        for key, value in (("min", "893dee8e-2bef-41e0-89c6-b55d0929964c"),
                           ("max", "bc5038f7-23e0-4960-96da-33abaf5935ec")):
            index = ct.c_ulong()
            read = api.PowerReadACValueIndex if status[0] == 1 else api.PowerReadDCValueIndex
            if read(None, guid_ptr, group, uuid.UUID(value).bytes_le, ct.byref(index)):
                raise OSError("processor power policy query failed")
            result["processor_" + key + "_pct"] = index.value
        return result
    finally:
        ct.windll.kernel32.LocalFree(guid_ptr)


def affinity(handle):
    mask, system = ct.c_size_t(), ct.c_size_t()
    if not ct.windll.kernel32.GetProcessAffinityMask(handle, ct.byref(mask), ct.byref(system)):
        raise ct.WinError()
    return mask.value


def set_affinity(handle, mask):
    if not ct.windll.kernel32.SetProcessAffinityMask(handle, ct.c_size_t(mask)):
        raise ct.WinError()


def measure(version, mode, raw, label):
    exe = executable(version).resolve()
    args = [str(exe), "41", VERSIONS[version][1], CPU, mode]
    parent = ct.c_void_p(-1)
    original = affinity(parent)
    power_before = power()
    stdout = raw / (label + ".jsonl")
    stderr = raw / (label + ".stderr")
    with stdout.open("xb") as out, stderr.open("xb") as err:
        set_affinity(parent, 1 << CORE)  # Child inherits before any benchmark code runs.
        try:
            start_cpu = cpu_sample()
            start_ns = perf_counter_ns()
            proc = subprocess.Popen(args, stdout=out, stderr=err, creationflags=subprocess.NORMAL_PRIORITY_CLASS)
        finally:
            set_affinity(parent, original)
        h = ct.c_void_p(int(proc._handle))
        mask = affinity(h)
        priority = ct.windll.kernel32.GetPriorityClass(h)
        code = proc.wait()
        end_ns = perf_counter_ns()
        end_cpu = cpu_sample()
        times = [ct.c_uint64() for _ in range(4)]
        if not ct.windll.kernel32.GetProcessTimes(h, *(ct.byref(t) for t in times)):
            raise ct.WinError()
    created, exited, kernel, user = (t.value for t in times)
    return dict(pid=proc.pid, argv=args, start_utc=utc(created), end_utc=utc(exited),
                affinity_mask=mask, priority_class=priority, power_before=power_before,
                power_after=power(), exit_code=code, cpu_ticks_100ns=kernel+user,
                elapsed_ticks_100ns=exited-created, counter_window_ns=end_ns-start_ns,
                busy_total_ticks_before=start_cpu, busy_total_ticks_after=end_cpu,
                stderr=stderr.read_text(encoding="utf8", errors="replace"),
                stdout=stdout.read_text(encoding="utf8").splitlines())


def check_run(record, manifest, phase):
    if (record["exit_code"] or record["affinity_mask"] != 1 << CORE or record["priority_class"] != 32
            or not record["power_before"] == record["power_after"] == manifest["power"]):
        raise RuntimeError("environment or process mismatch; see saved run")
    header, *rows = map(json.loads, record["stdout"])
    assert header == dict(commit=VERSIONS[record["version"]][1], cpu=CPU, compiler="MSVC 19.52.37029.0",
                          config="Release", freetype="2.14.3", harfbuzz="14.2.1", probes=False, warmups=3)
    assert len(rows) == (6 if phase == "pilot" else 24)
    assert len({(r["input"], r["px"], r["api"], r["state"]) for r in rows}) == len(rows)
    for r in rows:
        ns = sorted(r["ns_samples"])
        assert len(ns) == r["n"] == 41 and [ns[i] for i in (4, 20, 36)] == r["ns_p10_p50_p90"]


def run(directory, phase):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf8"))
    if {v: list(spec) for v, spec in VERSIONS.items()} != manifest["versions"]:
        raise RuntimeError("comparison differs from the frozen executable specification")
    if files() != manifest["sha256"] or power() != manifest["power"]:
        raise RuntimeError("frozen files or power settings changed")
    if phase == "main" and manifest.get("pilot_required", True):
        from fixed_pairs import load_pairs, read_runs
        pilot_path = directory / "pilot.jsonl"
        pilot = read_runs(pilot_path)
        expected = [(b, p, o, s, v) for b, orders in enumerate(manifest["orders"]["pilot"], 1)
                    for p, o in enumerate(orders, 1) for s, v in enumerate(o)]
        if [(r["block"], r["pair"], r["order"], r["slot"], r["version"]) for r in pilot] != expected:
            raise RuntimeError("incomplete or out-of-order pilot")
        for record in pilot:
            check_run(record, manifest, "pilot")
        rows = load_pairs(pilot_path)
        if len(rows) != 24 or any(abs(r["reduction_pct"]) >= 10 for r in rows):
            raise RuntimeError("main series blocked by pilot")
    raw = directory / (phase + "-stdout")
    raw.mkdir()
    with (directory / (phase + ".jsonl")).open("x", encoding="utf8", newline="\n") as out:
        for block, orders in enumerate(manifest["orders"][phase], 1):
            for pair, order in enumerate(orders, 1):
                for slot, version in enumerate(order):
                    label = f"{block}-{pair}-{order}-{slot}"
                    rec = measure(version, manifest["mode"][phase], raw, label)
                    rec.update(phase=phase, block=block, pair=pair, order=order, slot=slot, version=version)
                    out.write(json.dumps(rec, ensure_ascii=False, separators=(",", ":")) + "\n")
                    out.flush()
                    check_run(rec, manifest, phase)
    if files() != manifest["sha256"]:
        raise RuntimeError("file changed during measurement")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=["freeze", "pilot", "main"])
    parser.add_argument("directory", type=Path)
    parser.add_argument("--comparison", type=Path,
                        help="JSON mapping A and B to [executable path, commit SHA, executable SHA-256]")
    parser.add_argument("--main-only", action="store_true",
                        help="freeze only the fixed four-block main schedule")
    args = parser.parse_args()
    if args.comparison:
        VERSIONS = json.loads(args.comparison.read_text(encoding="utf-8-sig"))
        if set(VERSIONS) != {"A", "B"} or any(len(spec) != 3 for spec in VERSIONS.values()):
            parser.error("comparison must specify both executable paths, commits and hashes")
    if args.main_only and args.phase != "freeze":
        parser.error("--main-only applies to freeze")
    if args.phase == "freeze":
        args.directory.mkdir(parents=True, exist_ok=True)
        save(args.directory / "manifest.json", dict(
            frozen_utc=datetime.now(timezone.utc).isoformat(), cwd=str(Path.cwd()),
            os=platform.platform(), cpu=CPU, logical_cpu_count=os.cpu_count(), versions=VERSIONS,
            cpu_index=CORE, affinity_mask=1 << CORE, priority_class="NORMAL_PRIORITY_CLASS",
            power=power(), sha256=files(), pilot_required=not args.main_only,
            orders=dict(pilot=[] if args.main_only else PILOT, main=MAIN),
            mode=dict(pilot="--solid-noto", main="--solid-apis"), warmups=3, repetitions=41,
            pilot_stop=None if args.main_only else
            "Any of the six Noto conditions in any AA/BB pair has absolute drift >=10%, or environment mismatch."))
    else:
        run(args.directory, args.phase)
