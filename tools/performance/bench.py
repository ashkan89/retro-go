"""Prepare replay manifests, run native benchmarks and compare matched captures."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
MODES = ("normal", "no-lcd", "no-audio", "core", "unprofiled")
CORES = ("nes", "fds", "gb", "gbc", "gba", "snes", "sms", "gg", "col", "lnx", "gw", "pce",
         "md", "msx", "spectrum", "a26", "a78", "doom")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def manifest(args):
    path = Path(str(args.rom) + ".bench")
    limit = 600 if args.core in ("nes", "fds") else 3600
    if not (0 <= args.warmup <= limit and 1 <= args.seconds <= limit):
        raise ValueError(f"Duration must be between 1 and {limit} seconds")
    lines = [f"mode {args.mode}", f"warmup {args.warmup}", f"seconds {args.seconds}"]
    previous = -1
    for event in args.event:
        frame, keys, *side = event.split(",")
        if len(side) > 1:
            raise ValueError("Expected FRAME,HEX_MASK[,SIDE]")
        frame, keys = int(frame), int(keys, 16)
        side = int(side[0]) if side else -1
        if not previous < frame <= (100000 if limit == 600 else 1000000):
            raise ValueError("Frame numbers must increase")
        if not 0 <= keys <= (255 if limit == 600 else 65535) or (limit != 600 and keys & 0xc0):
            raise ValueError("Invalid gameplay mask")
        if side != -1 and (args.core != "fds" or not 0 <= side <= 255):
            raise ValueError("Disk-side changes require FDS")
        previous = frame
        lines.append(f"frame {frame} {keys:x} {side}")
    if len(args.event) > 1024:
        raise ValueError("Too many events")
    with path.open("x", encoding="ascii") as output:
        output.write("\n".join(lines) + "\n")
    print(path)


def report_fields(line):
    fields = {}
    for entry in line.split():
        key, value = entry.split("=", 1)
        if key in fields:
            raise ValueError(f"Repeated field {key}")
        if key in ("app", "target", "core", "name", "sink"):
            fields[key] = value
        else:
            fields[key] = float(value) if "." in value else int(value)
            if not math.isfinite(fields[key]):
                raise ValueError("Non-finite measurement")
    return fields


def parse_serial(lines):
    rows = []
    for line in lines:
        if "RG-PERF " in line:
            row = report_fields(line.split("RG-PERF ", 1)[1])
            if row["v"] != 1 or row["elapsed_us"] <= 0 or row["frames"] <= 0:
                raise ValueError("Unsupported or incomplete RG-PERF record")
            if not 0 <= row["mode"] < len(MODES):
                raise ValueError("Unknown mode")
            row["mode"] = MODES[row["mode"]]
            row["source"] = "board"
            row["stages"] = []
            row["fps"] = row["frames"] * 1e6 / row["elapsed_us"]
            row["frame_mean_us"] = row["elapsed_us"] / row["frames"]
            if "work_us" in row:
                row["work_mean_us"] = row["work_us"] / row["frames"]
            if row.get("input_count"):
                row["input_mean_us"] = row["input_us"] / row["input_count"]
            row["rendered_fps"] = row["raster"] * 1e6 / row["elapsed_us"]
            row["lcd_fps"] = row["completed"] * 1e6 / row["elapsed_us"]
            row["lcd_bytes_sec"] = row["lcd_bytes"] * 1e6 / row["elapsed_us"]
            row["underruns"] = row["gaps"]
            row["settings"] = {key: row.get(key) for key in ("sink", "scaling", "filter", "viewport_w",
                                                                "viewport_h", "frameskip", "manual")}
            if row["mode"] in ("core", "no-audio"):
                row["underruns"] = row["overruns"] = None
            if "dma_frames" in row:
                row["dma_hz"] = row["dma_frames"] * 1e6 / row["elapsed_us"]
            if row["mode"] == "unprofiled":
                for key in ("p50", "p95", "p99", "max", "misses", "qmin", "qmax"):
                    row[key] = None
            rows.append(row)
        elif "RG-STAGE " in line and rows:
            stage = report_fields(line.split("RG-STAGE ", 1)[1])
            if stage["calls"] <= 0:
                raise ValueError("Invalid stage call count")
            stage["cycles_per_call"] = stage["cycles"] / stage["calls"]
            stage["us_per_frame"] = stage["cycles"] / rows[-1]["mhz"] / rows[-1]["frames"]
            rows[-1]["stages"].append(stage)
    for row in rows:
        row["stages"].sort(key=lambda stage: stage["cycles"], reverse=True)
    return rows


def parse_nestopia(stream):
    rows = []
    for fields in csv.DictReader(stream):
        if None in fields or any(value is None for value in fields.values()):
            raise ValueError("Truncated Nestopia CSV")
        mode = int(fields["mode"])
        if not 0 <= mode < len(MODES):
            raise ValueError("Unknown Nestopia mode")
        frames = int(fields["frames"])
        seconds = float(fields["wall_s"])
        if frames <= 0 or seconds <= 0:
            raise ValueError("Empty Nestopia benchmark")
        rows.append(dict(source="board", core="nes", mode=MODES[mode], mhz=int(fields["cpu_mhz"]),
                         native=float(fields["native_fps"]), fps=frames / seconds, frames=frames,
                         frame_mean_us=seconds * 1e6 / frames, p99=int(fields["p99_us"]) if mode != 4 else None,
                         submitted=int(fields["submitted"]), dropped=int(fields["skipped_submissions"]),
                         unchanged=int(fields["unchanged_updates"]), lcd_fps=None,
                         changed_transfer_fps=float(fields["changed_transfer_fps"]),
                         underruns=int(fields["i2s_dma_gap_events"]), overruns=None,
                         failed=int(fields["failed_audio_submissions"]),
                         free_int=int(fields["free_internal_bytes"]), free_ext=int(fields["free_psram_bytes"]),
                         settings={key: fields[key] for key in ("scaling", "filter", "viewport_w", "viewport_h",
                                                               "frameskip", "sink", "sink_hz", "sprite_limit",
                                                               "crop_x", "crop_y", "warmup_frames")}))
    return rows


def parse(args):
    with args.capture.open(encoding="utf-8-sig", newline="") as stream:
        if args.capture.suffix == ".csv":
            rows = parse_nestopia(stream)
        else:
            rows = parse_serial(stream)
    if not rows:
        raise ValueError("No complete performance records")
    for row in rows:
        if args.rom.suffix.lower() == ".fds" and row["core"] == "nes":
            row["core"] = "fds"
        row["revision"] = args.revision
        row["workload"] = digest(args.rom)
        row["replay"] = digest(args.manifest)
        row["initial_state"] = digest(args.state) if args.state else "cold"
        row["build"] = args.build
        if args.target and row.get("target", args.target).lower() != args.target.lower():
            raise ValueError("Target disagrees with capture")
        if args.target:
            row["target"] = args.target.upper()
        if args.chip and row.get("rev", args.chip) != args.chip:
            raise ValueError("Chip revision disagrees with capture")
        if args.chip:
            row["rev"] = args.chip
        if "rev" not in row or "target" not in row:
            raise ValueError("Nestopia CSV requires --chip and --target")
        print(json.dumps(row))


def host(args):
    command = [sys.executable, str(args.root.resolve() / "tools/test_nestopia.py"), "--benchmark", str(args.rom),
               "--cxx", args.cxx, "--repeat", str(args.repeat), "--opt-level", str(args.opt),
               "--artifacts", str(args.artifacts)]
    manifest_path = args.manifest or Path(str(args.rom) + ".bench")
    if args.manifest:
        command.extend(["--manifest", str(args.manifest.resolve())])
    if args.bios:
        command.extend(["--bios", str(args.bios)])
    if args.copy:
        command.append("--benchmark-copy")
    output = subprocess.check_output(command, text=True, cwd=ROOT)
    for line in output.splitlines():
        if line.startswith("{"):
            row = json.loads(line)
            row.update(source="host", core="fds" if args.rom.suffix.lower() == ".fds" else "nes",
                       mode="core", workload=digest(args.rom),
                       replay=digest(manifest_path) if manifest_path.exists() else "default",
                       bios=digest(args.bios) if args.bios else None, opt=args.opt,
                       compiler=args.cxx, copy=args.copy, build=args.build, revision=args.revision,
                       fps=row["frames"] / (row["core_seconds"] + row["blit_seconds"]))
            row["frame_mean_us"] = 1e6 / row["fps"]
            print(json.dumps(row))


def compare(before, after):
    identity = ("source", "app", "core", "mode", "workload", "replay", "initial_state", "bios",
                "target", "rev", "mhz", "native", "speed", "frames", "settings", "opt", "compiler",
                "rate", "native_fps", "sample_rate", "kernel", "copy")
    def key(row):
        return tuple(row.get(field) for field in identity)
    if not before or not after or any(key(row) != key(before[0]) for row in before + after):
        raise ValueError("Compare only runs with matching workloads, hardware and settings")
    for name in ("pcm_hash", "rgb565_hash", "pcm_frames", "disk_changes", "state_hash", "code_hash", "size"):
        if any(row.get(name) != before[0].get(name) for row in before + after):
            raise ValueError(f"Regression in {name}")
    source = before[0]["source"]
    metric = "instructions" if source == "qemu-rv32" else "fps"
    first = statistics.median(row[metric] for row in before)
    last = statistics.median(row[metric] for row in after)
    result = {"source": source, "core": before[0].get("core"), "metric": metric,
              "before": first, "after": last, "change_percent": 100 * (last / first - 1),
              "runs_before": len(before), "runs_after": len(after)}
    for field in ("frame_mean_us", "work_mean_us", "p99", "max", "input_mean_us", "rendered_fps", "lcd_fps", "dropped", "underruns",
                  "overruns", "failed", "used_int", "used_ext", "free_int", "free_ext", "cpu0", "cpu1"):
        if all(row.get(field) is not None for row in before + after):
            result[field] = [statistics.median(row[field] for row in group) for group in (before, after)]
    return result


def sweep(args):
    """Run one harness against both trees and check each output before comparing."""
    for name in ("gnuboy", "gpsp", "pce", "genesis", "pcm", "kernels"):
        command = [sys.executable, "-B", str(Path(__file__).with_name(name + ".py")),
                   "--cc", args.cc, "--qemu", args.qemu]
        for opt in (("2", "3", "s") if name == "kernels" else (None,)):
            flags = ["--opt", opt] if opt else []
            captures = []
            for root in ([ROOT] if opt else [args.baseline, ROOT]):
                # The original bus reads past the map at 0xffff. Check the
                # whole address range on the corrected implementation.
                extra = ["--cb-only"] if name == "gnuboy" and root != ROOT else []
                result = subprocess.check_output(command + flags + extra + ["--root", str(root)], text=True)
                captures.append({row["kernel"]: row for row in map(json.loads, result.splitlines())})
            before, after = captures[0], captures[-1]
            if not before or before.keys() != after.keys():
                raise ValueError(f"{name}: mismatched case list")
            for kernel, row in after.items():
                if opt:
                    # The pixel harness compares its own scalar reference, including odd widths.
                    if not row["pixels_equal"]:
                        raise ValueError(f"{kernel}: pixel mismatch")
                    reference = dict(row, instructions=row["reference_instructions"])
                else:
                    reference = before[kernel]
                result = compare([reference], [row])
                result.update(kernel=kernel, opt=opt or ("3" if name in ("pce", "gnuboy") else "2"))
                for key in ("state_hash", "code_hash", "size", "pcm_hash", "pixels_equal"):
                    if key in row:
                        result[key] = row[key]
                print(json.dumps(result))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    prepare = commands.add_parser("prepare")
    prepare.add_argument("rom", type=Path)
    prepare.add_argument("--core", required=True, choices=CORES)
    prepare.add_argument("--mode", choices=MODES, default="normal")
    prepare.add_argument("--warmup", type=int, default=10)
    prepare.add_argument("--seconds", type=int, default=60)
    prepare.add_argument("--event", action="append", default=[], metavar="FRAME,HEX_MASK[,SIDE]")
    prepare.set_defaults(action=manifest)
    capture = commands.add_parser("parse")
    capture.add_argument("capture", type=Path)
    capture.add_argument("--target")
    capture.add_argument("--chip", type=int)
    capture.add_argument("--state", type=Path)
    capture.set_defaults(action=parse)
    native = commands.add_parser("host")
    native.add_argument("--root", type=Path, default=ROOT, help="Checkout containing the Nestopia test runner")
    native.add_argument("--cxx", default="c++")
    native.add_argument("--repeat", type=int, default=5)
    native.add_argument("--opt", type=int, choices=range(4), default=3)
    native.add_argument("--artifacts", type=Path, default=ROOT / "build/performance/host")
    native.add_argument("--bios", type=Path)
    native.add_argument("--copy", action="store_true")
    native.set_defaults(action=host)
    rv = commands.add_parser("rv32")
    rv.add_argument("--baseline", required=True, type=Path)
    rv.add_argument("--cc", default="riscv32-esp-elf-gcc")
    rv.add_argument("--qemu", default="qemu-system-riscv32")
    rv.set_defaults(action=sweep)
    for command in (capture, native):
        command.add_argument("--rom", type=Path, required=True)
        command.add_argument("--manifest", type=Path, required=command is capture)
        command.add_argument("--revision", required=True)
        command.add_argument("--build", required=True)
    comparison = commands.add_parser("compare")
    comparison.add_argument("before", type=Path)
    comparison.add_argument("after", type=Path)
    comparison.set_defaults(action=lambda args: print(json.dumps(compare(*[
        [json.loads(line) for line in path.read_text().splitlines() if line.strip()]
        for path in (args.before, args.after)]), indent=2)))
    args = parser.parse_args()
    try:
        args.action(args)
    except (ValueError, KeyError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
