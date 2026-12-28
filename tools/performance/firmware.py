"""Verify P4 build identity and extract static memory use from the final ELFs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from release import APPS, validate_image


def check_header(data, name, revision_range):
    # ESP-IDF 5.5.5 esp_image_header_t stores the chip ID, legacy
    # minimum revision and the full minimum and maximum revisions.
    if len(data) < 24 or data[0] != 0xE9:
        raise ValueError(f"{name}: invalid image header")
    chip, minimum, maximum = struct.unpack_from("<HxHH", data, 12)
    if chip != 0x12 or (minimum, maximum) != revision_range:
        raise ValueError(f"{name}: wrong chip or revision range")


def inspect(directory, target, profile, version, size_tool):
    p4x = target.startswith("esp32-p4x-")
    expected = {
        "CONFIG_ESP32P4_REV_MIN_FULL": "301" if p4x else "100",
        "CONFIG_ESP32P4_REV_MAX_FULL": "399" if p4x else "199",
        "CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ": "400",
        "CONFIG_SPIRAM_SPEED": "250" if p4x else "200",
        "CONFIG_CACHE_L2_CACHE_LINE_SIZE": "64",
    }
    image = directory / f"retro-go_{version}_{target}.img"
    result = validate_image(image, version, target)
    packed = image.read_bytes()
    revisions = (int(expected["CONFIG_ESP32P4_REV_MIN_FULL"]), int(expected["CONFIG_ESP32P4_REV_MAX_FULL"]))
    bootloader = (directory / "factory/bootloader/bootloader.bin").read_bytes()
    check_header(bootloader, "bootloader", revisions)
    if packed[0x2000:0x2000 + len(bootloader)] != bootloader:
        raise ValueError("Bootloader differs from the built binary")
    result["bootloader_sha256"] = hashlib.sha256(bootloader).hexdigest()
    result["revision_range"] = revisions
    result["cpu_mhz"] = int(expected["CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ"])
    result["psram_mhz"] = int(expected["CONFIG_SPIRAM_SPEED"])
    partitions = {}
    for offset in range(0x8000, 0x8c00, 32):
        entry = packed[offset:offset + 32]
        if entry[:2] != b"\xaa\x50":
            break
        if entry[2] == 0:
            partitions[entry[12:28].rstrip(b"\0").decode()] = struct.unpack_from("<II", entry, 4)
    result["profile"] = profile
    result["apps"] = {}
    for app in APPS + ("gbsp",):
        folder = directory / app
        sdk = dict(line.split("=", 1) for line in (folder / "sdkconfig").read_text().splitlines()
                   if line.startswith("CONFIG_") and "=" in line)
        for key, value in expected.items():
            if sdk.get(key) != value:
                raise ValueError(f"{app}: {key} is {sdk.get(key)}, expected {value}")
        if (sdk.get("CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3") == "y") == p4x:
            raise ValueError(f"{app}: wrong pre-v3 clock override")
        ninja = (folder / "build.ninja").read_text(encoding="utf-8")
        clock = "port/esp32p4/rtc_clk.c.obj:" if p4x else "esp-idf-patch/v5.5.5/rtc_clk.c.obj:"
        if clock not in ninja:
            raise ValueError(f"{app}: wrong clock driver")
        if (sdk.get("CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS") == "y") != (profile == "profiling"):
            raise ValueError(f"{app}: wrong FreeRTOS profiling configuration")
        data = (folder / (app + ".bin")).read_bytes()
        check_header(data, app, revisions)
        start, capacity = partitions[app]
        if len(data) > capacity or packed[start:start + len(data)] != data:
            raise ValueError(f"{app}: partition differs from the built binary")
        if (b"RG-PERF v=1" in data) != (profile == "profiling"):
            raise ValueError(f"{app}: unexpected profiler presence")
        sections = subprocess.check_output([size_tool, "-A", folder / (app + ".elf")], text=True)
        sizes = {}
        for line in sections.splitlines():
            fields = line.split()
            if len(fields) == 3 and fields[0].startswith(".") and fields[1].isdigit():
                sizes[fields[0]] = int(fields[1])
        result["apps"][app] = {
            "bytes": len(data), "headroom": capacity - len(data), "sha256": hashlib.sha256(data).hexdigest(),
            "sections": {key: value for key, value in sizes.items() if not key.startswith(".debug")},
        }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True)
    parser.add_argument("--size", default="riscv32-esp-elf-size")
    parser.add_argument("--target", action="append")
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--build", action="store_true", help="Build before checking the images")
    actions.add_argument("--pack", action="store_true", help="Repack existing binaries before checking")
    args = parser.parse_args()
    targets = args.target or ["esp32-p4-n16r32-ili9488", "esp32-p4x-n16r32-ili9488"]
    for target in targets:
        for profile in ("performance", "profiling"):
            directory = ROOT / "build/performance" / target / profile
            if args.build or args.pack:
                subprocess.run([sys.executable, "rg_tool.py", "--target", target,
                                "--perf-profile", profile, "build-img" if args.build else "pack-img"], cwd=ROOT,
                               env=dict(os.environ, PROJECT_VER=args.version), check=True)
            report = inspect(directory, target, profile, args.version, args.size)
            (directory / "report.json").write_text(json.dumps(report, indent=2) + "\n")
            print(f"{target} {profile} {report['size']} bytes, {len(report['apps'])} apps")


if __name__ == "__main__":
    main()
