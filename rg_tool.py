#!/usr/bin/env python3
import argparse
import subprocess
import shutil
import glob
import sys
import re
import os
import struct
import time
import zlib
from tools.mkfw import partition_bounds

DEFAULT_TARGET = os.getenv("RG_TOOL_TARGET", "odroid-go")
DEFAULT_BAUD = os.getenv("RG_TOOL_BAUD", "1152000")
DEFAULT_PORT = os.getenv("RG_TOOL_PORT", "COM3")
DEFAULT_APPS = os.getenv("RG_TOOL_APPS", "launcher retro-core prboom-go gwenesis fmsx retro-legacy")
PROJECT_NAME = os.getenv("PROJECT_NAME", "Retro-Go")
PROJECT_ICON = os.getenv("PROJECT_ICON", "assets/icon.raw")
PROJECT_APPS = {
  # Project name  Type, SubType, Size
  'factory':      [0, 0, 1048576],
  'launcher':     [0, 16, 1048576],
  'retro-core':   [0, 16, 1048576],
  'prboom-go':    [0, 16, 786432],
  'gwenesis':     [0, 16, 1048576],
  'fmsx':         [0, 16, 589824],
  'retro-legacy': [0, 16, 2097152],
  'gbsp':         [0, 16, 2097152],
  'psx':          [0, 16, 3145728],
}
# PROJECT_APPS = {}
# for t in glob.glob("*/CMakeLists.txt"):
#     name = os.path.basename(os.path.dirname(t))
#     if name not in PROJECT_APPS:
#         PROJECT_APPS[name] = [0, 0, 0]
try:
    PROJECT_VER = os.getenv("PROJECT_VER") or subprocess.check_output(
        "git describe --tags --abbrev=5 --dirty --always", shell=True
    ).decode().rstrip()
except:
    PROJECT_VER = "unknown"
FW_FORMAT = "none"
NETWORKING_SUPPORTED = True
FACTORY_PARTITION_SPAN = 0

TARGETS = []
for t in glob.glob("components/retro-go/targets/*/config.h"):
    TARGETS.append(os.path.basename(os.path.dirname(t)))

IDF_TARGET = os.getenv("IDF_TARGET", "esp32")
IDF_PATH = os.getenv("IDF_PATH")
if not IDF_PATH:
    exit("IDF_PATH is not defined. Are you running inside esp-idf environment?")

if os.name == 'nt':
    IDF_PY = os.path.join(IDF_PATH, "tools", "idf.py")
    IDF_MONITOR_PY = os.path.join(IDF_PATH, "tools", "idf_monitor.py")
    ESPTOOL_PY = os.path.join(IDF_PATH, "components", "esptool_py", "esptool", "esptool.py")
    PARTTOOL_PY = os.path.join(IDF_PATH, "components", "partition_table", "parttool.py")
    GEN_ESP32PART_PY = os.path.join(IDF_PATH, "components", "partition_table", "gen_esp32part.py")
else:
    IDF_PY = "idf.py"
    IDF_MONITOR_PY = "idf_monitor.py"
    ESPTOOL_PY = "esptool.py"
    PARTTOOL_PY = "parttool.py"
    GEN_ESP32PART_PY = "gen_esp32part.py"
MKFW_PY = os.path.join("tools", "mkfw.py")


def run(cmd, cwd=None, check=True):
    print(f"Running command: {' '.join(cmd)}")
    # Use the active interpreter for our packer even on a CRLF checkout
    # mounted in WSL. IDF's tools still come from the selected environment.
    if cmd[0] == MKFW_PY or (os.name == 'nt' and cmd[0].endswith(".py")):
        return subprocess.run([sys.executable, *cmd], cwd=cwd, check=check)
    return subprocess.run(cmd, shell=False, cwd=cwd, check=check)


def parse_size(value):
    value = str(value).strip('"').upper()
    match = re.fullmatch(r"(\d+)([KM])B?", value)
    return int(match[1]) * (1024 if match[2] == "K" else 1048576) if match else int(value, 0)


def image_size(parts, fatsize=0):
    end = 0x10000
    next_offset = end
    for app, (part_type, _, size) in parts.items():
        offset, size = partition_bounds(next_offset, part_type, size, app_size_alignment=0x1000)
        end = offset + size
        next_offset = end
        if app == "factory":
            next_offset = max(end, offset + FACTORY_PARTITION_SPAN)
    if fatsize:
        offset, size = partition_bounds(next_offset, 1, fatsize)
        end = offset + size
    return end + 256  # Updater metadata/CRC footer.


def build_dir(app):
    if args.perf_profile:
        return os.path.abspath(os.path.join("build", "performance", args.target, args.perf_profile, app))
    return os.path.join(app, "build")


def image_partitions(apps, target, fatsize=0):
    defaults = read_sdkconfig(f"components/retro-go/targets/{target}/sdkconfig")
    capacity = defaults.get("CONFIG_ESPTOOLPY_FLASHSIZE")
    capacity = parse_size(capacity) if capacity else None
    binaries = {app: os.path.getsize(os.path.join(build_dir(app), app + ".bin")) for app in apps}
    parts = {app: list(PROJECT_APPS[app]) for app in apps}

    if FACTORY_PARTITION_SPAN:
        for usage in (95, 99, 100):
            for app, binary_size in binaries.items():
                # Tighten the final slot, where each reclaimed sector reduces image size.
                app_usage = max(99, usage) if app == apps[-1] else usage
                size = (binary_size * 100 + app_usage - 1) // app_usage
                if app == "factory" and binary_size <= FACTORY_PARTITION_SPAN:
                    size = min(size, FACTORY_PARTITION_SPAN)
                _, parts[app][2] = partition_bounds(0, parts[app][0], size, app_size_alignment=0x1000)
            end = image_size(parts, fatsize)
            if capacity is None or end <= capacity:
                break
        if usage > 95 and capacity is not None and end <= capacity:
            print(f"Using {usage}% app partition targets to fit available flash")
    else:
        effective_parts = {app: (kind, subtype, max(size, binaries[app]))
                           for app, (kind, subtype, size) in parts.items()}
        end = image_size(effective_parts, fatsize)

    if capacity is not None and end > capacity:
        raise ValueError(f"Image needs {end} bytes, but {target} has {capacity} bytes of flash. "
                         "Reduce the selected apps or partition sizes.")
    if capacity is not None:
        print(f"Flash capacity checked: {end}/{capacity} bytes")
    return parts


def build_image(apps, output_file, img_type="odroid", fatsize=0, target="unknown", version="unknown"):
    print("Building firmware image with: %s\n" % " ".join(apps))
    fatsize = parse_size(fatsize) if fatsize else 0
    raw_image = img_type not in ["odroid", "esplay"]
    parts = image_partitions(apps, target, fatsize) if raw_image else PROJECT_APPS
    pack_args = [MKFW_PY, "--type", img_type, "--name", PROJECT_NAME, "--icon", PROJECT_ICON, "--version", version]

    if raw_image:
        # Check the embedded IDF app descriptors before creating the image.
        # A partial rebuild may leave binaries from a previous PROJECT_VER.
        if args.perf_profile:
            for app in apps:
                with open(os.path.join(build_dir(app), app + ".bin"), "rb") as binary:
                    header = binary.read(80)
                if len(header) != 80 or struct.unpack_from("<I", header, 32)[0] != 0xABCD5432:
                    raise ValueError(f"{app}: missing ESP-IDF app descriptor")
                embedded = header[48:80].rstrip(b"\0").decode("ascii")
                if embedded != version:
                    raise ValueError(f"{app} ({args.perf_profile}) was built as {embedded}, expected {version}. "
                                     "Rebuild with the same PROJECT_VER before packing.")
        print("Building bootloader...")
        bootloader_file = os.path.abspath(os.path.join(build_dir(apps[0]), "bootloader", "bootloader.bin"))
        if not os.path.exists(bootloader_file):
            run([IDF_PY, "-B", os.path.abspath(build_dir(apps[0])), "bootloader"], cwd=apps[0])
        pack_args += ["--target", target, "--bootloader", bootloader_file]
        if FACTORY_PARTITION_SPAN and "factory" in apps:
            pack_args += ["--factory-span", str(FACTORY_PARTITION_SPAN)]

    pack_args += [output_file]

    ota_next_id = 16
    for app in apps:
        part = parts[app]
        subtype = part[1]
        if part[0] == 0 and (part[1] & 0xF0) == 0x10:  # Rewrite OTA indexes to maintain order
            subtype = ota_next_id
            ota_next_id += 1
        pack_args += [str(part[0]), str(subtype), str(part[2]), app, os.path.join(build_dir(app), app + ".bin")]
    if fatsize:
        pack_args += ["1", "129", str(fatsize), "vfs", "none"]

    run(pack_args)


def clean_app(app):
    print("Cleaning up app '%s'..." % app)
    if args.perf_profile:
        if os.path.isdir(build_dir(app)):
            shutil.rmtree(build_dir(app))
        return
    try:
        os.unlink(os.path.join(app, "sdkconfig"))
        os.unlink(os.path.join(app, "sdkconfig.old"))
    except:
        pass
    try:
        shutil.rmtree(os.path.join(app, "build"))
    except:
        pass
    print("Done.\n")


def read_sdkconfig(path):
    values = {}
    try:
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line.startswith("CONFIG_") and "=" in line:
                    key, value = line.split("=", 1)
                    values[key] = value
                elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
                    values[line[2:-11]] = "n"
    except FileNotFoundError:
        pass
    return values


def clean_stale_app_config(app, target_defaults):
    if not target_defaults:
        return

    app_sdkconfig = os.path.join(app, "sdkconfig")
    app_config = read_sdkconfig(app_sdkconfig)
    if not app_config:
        return

    stale_keys = [
        key for key, value in target_defaults.items()
        if key in app_config and app_config[key] != value
    ]
    if not stale_keys:
        return

    print("Target sdkconfig changed for '%s' (%s), cleaning stale build files..." % (app, ", ".join(stale_keys[:5])))
    try:
        os.unlink(app_sdkconfig)
    except FileNotFoundError:
        pass
    try:
        os.unlink(os.path.join(app, "sdkconfig.old"))
    except FileNotFoundError:
        pass
    try:
        shutil.rmtree(os.path.join(app, "build"))
    except FileNotFoundError:
        pass


def build_app(app, device_type, with_profiling=False, no_networking=False, is_release=False, perf_profile=None):
    # To do: clean up if any of the flags changed since last build
    print("Building app '%s'" % app)
    app_defaults = dict(TARGET_SDKCONFIG_DEFAULTS)
    app_defaults.update(read_sdkconfig(os.path.join(app, "sdkconfig.defaults")))
    app_defaults.update(read_sdkconfig(os.path.join(app, f"sdkconfig.defaults.{IDF_TARGET}")))
    if not perf_profile:
        clean_stale_app_config(app, app_defaults)
    args = [IDF_PY]
    if perf_profile:
        directory = build_dir(app)
        config = read_sdkconfig(os.path.join(directory, "sdkconfig"))
        if config and (config.get("CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS") == "y") != (perf_profile == "profiling"):
            raise ValueError(f"{app} has stale runtime statistics settings. Clean this profile before rebuilding.")
        profile_keys = ["CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ", "CONFIG_ESP32P4_SELECTS_REV_LESS_V3",
                        "CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3", "CONFIG_SPIRAM_SPEED_200M",
                        "CONFIG_SPIRAM_SPEED_250M"]
        size_keys = ("CONFIG_COMPILER_SAVE_RESTORE_LIBCALLS", "CONFIG_COMPILER_OPTIMIZATION_CHECKS_SILENT",
                     "CONFIG_LOG_DEFAULT_LEVEL_ERROR", "CONFIG_BT_NIMBLE_LOG_LEVEL_ERROR")
        profile_keys.extend(key for key in size_keys if key in app_defaults)
        radio_keys = ("CONFIG_RG_BLUETOOTH", "CONFIG_ESP_HOSTED_CP_TARGET_ESP32",
                      "CONFIG_ESP_HOSTED_CP_TARGET_ESP32C61", "CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6",
                      "CONFIG_ESP_HOSTED_NIMBLE_HCI_VHCI",
                      "CONFIG_BT_NIMBLE_TRANSPORT_UART", "CONFIG_ESP_HOSTED_ENABLE_PEER_DATA_TRANSFER")
        profile_keys.extend(key for key in radio_keys if key in app_defaults)
        for key in profile_keys:
            if config and config.get(key, "n") != app_defaults.get(key, "n"):
                raise ValueError(f"{app} has stale {key} in {directory}. Clean this profile before rebuilding.")
        args.extend(["-B", directory, "-DSDKCONFIG=" + os.path.join(directory, "sdkconfig")])
        if perf_profile == "profiling":
            defaults = os.path.abspath("tools/performance/sdkconfig.profiling")
            args.append(f"-DSDKCONFIG_DEFAULTS={target_sdkconfig};{defaults}")
    args.append(f"-DRG_PERF_PROFILE={int(perf_profile == 'profiling')}")
    args.append(f"-DRG_PROJECT_APP={app}")
    args.append(f"-DRG_PROJECT_VER={PROJECT_VER}")
    args.append(f"-DPROJECT_VER={PROJECT_VER}")
    args.append(f"-DRG_BUILD_TARGET=RG_TARGET_{re.sub(r'[^A-Z0-9]', '_', device_type.upper())}")
    args.append(f"-DRG_BUILD_RELEASE={1 if is_release else 0}")
    args.append(f"-DRG_ENABLE_PROFILING={1 if with_profiling else 0}")
    args.append(f"-DRG_ENABLE_NETWORKING={int(NETWORKING_SUPPORTED and not no_networking)}")
    # Game apps normally omit networking. Bluetooth needs the board's shared
    # Hosted transport even when the user has disabled Wi-Fi during gameplay.
    game_radio = (NETWORKING_SUPPORTED and not no_networking
                  and app_defaults.get("CONFIG_RG_BLUETOOTH") == "y")
    args.append(f"-DRG_GAME_NETWORKING={int(game_radio)}")
    args.append("app")
    # IDF checks each binary against this placeholder. The image packer sizes
    # the real partitions from the binaries and checks the board's flash limit.
    partition_table = ("# This table isn't used, it's just needed to avoid esp-idf build failures.\n"
                       "dummy, app, ota_0, 65536, 3670016\n")
    try:
        with open("partitions.csv", "r") as f:
            current_partition_table = f.read()
    except FileNotFoundError:
        current_partition_table = None
    # Every app shares this placeholder. Rewriting identical contents forces
    # CMake/partition regeneration in other apps and defeats incremental builds.
    if current_partition_table != partition_table:
        with open("partitions.csv", "w") as f:
            f.write(partition_table)
    run(args, cwd=os.path.join(os.getcwd(), app))
    print("Done.\n")


def flash_app(app, port, baudrate=1152000):
    os.putenv("ESPTOOL_CHIP", IDF_TARGET)
    os.putenv("ESPTOOL_BAUD", str(baudrate))
    os.putenv("ESPTOOL_PORT", port)
    if not os.path.exists("partitions.bin"):
        print("Reading device's partition table...")
        run([ESPTOOL_PY, "read_flash", "0x8000", "0x1000", "partitions.bin"], check=False)
        run([GEN_ESP32PART_PY, "partitions.bin"], check=False)
    app_bin = os.path.join(build_dir(app), app + ".bin")
    print(f"Flashing '{app_bin}' to port {port}")
    run([PARTTOOL_PY, "--partition-table-file", "partitions.bin", "write_partition", "--partition-name", app, "--input", app_bin])
    print("Done.\n")


def flash_image(image_file, port, baudrate=1152000):
    os.putenv("ESPTOOL_CHIP", IDF_TARGET)
    os.putenv("ESPTOOL_BAUD", str(baudrate))
    os.putenv("ESPTOOL_PORT", port)
    print(f"Flashing image file '{image_file}' to {port}")
    run([ESPTOOL_PY, "write_flash", "--flash_size", "detect", "0x0", image_file])
    print("Done.\n")


def monitor_app(app, port, baudrate=115200):
    print(f"Starting monitor for app {app} on port {port}")
    elf_file = os.path.abspath(os.path.join(build_dir(app), app + ".elf"))
    if os.path.exists(elf_file):
        run([IDF_MONITOR_PY, "--port", port, elf_file])
    else: # We must pass a file to idf_monitor.py but it doesn't have to be valid with -d
        run([IDF_MONITOR_PY, "--port", port, "-d", sys.argv[0]])


parser = argparse.ArgumentParser(description="Retro-Go build tool")
parser.add_argument(
# To do: Learn to use subcommands instead...
    "command", choices=["build-fw", "build-img", "pack-img", "release", "build", "clean", "flash", "monitor", "run", "profile", "install"],
    help="Use pack-img to assemble the selected existing app binaries after incremental builds."
)
parser.add_argument(
    "apps", nargs="*", default="all", choices=["all"] + list(PROJECT_APPS.keys())
)
parser.add_argument(
    "--target", default=DEFAULT_TARGET, choices=set(TARGETS), help="Device to target"
)
parser.add_argument(
    "--no-networking", action="store_const", const=True, help="Build without networking support"
)
parser.add_argument(
    "--release-build", action="store_true", help="Use release logging/settings without cleaning existing builds"
)
parser.add_argument(
    "--perf-profile", choices=("performance", "profiling"),
    help="Build an isolated P4 image with production settings or lightweight profiling"
)
parser.add_argument(
    "--port", default=DEFAULT_PORT, help="Serial port to use for flash and monitor"
)
parser.add_argument(
    "--baud", default=DEFAULT_BAUD, help="Serial baudrate to use for flashing"
)
parser.add_argument(
    "--fatsize", help="Add FAT storage partition of provided size (500K, 5M,...) to the built image."
)
args = parser.parse_args()

if os.path.exists(f"components/retro-go/targets/{args.target}/env.py"):
    with open(f"components/retro-go/targets/{args.target}/env.py", "rb") as f:
        prev_idf_target = os.getenv("IDF_TARGET")
        exec(f.read())
         # Detect if env.py modified os.environ[IDF_TARGET] instead of IDF_TARGET (old behavior)
        if os.getenv("IDF_TARGET") != prev_idf_target:
            IDF_TARGET = os.getenv("IDF_TARGET")

if os.path.exists(f"components/retro-go/targets/{args.target}/sdkconfig"):
    target_sdkconfig = os.path.abspath(f"components/retro-go/targets/{args.target}/sdkconfig")
    TARGET_SDKCONFIG_DEFAULTS = read_sdkconfig(target_sdkconfig)
    os.putenv("SDKCONFIG_DEFAULTS", target_sdkconfig)
else:
    TARGET_SDKCONFIG_DEFAULTS = {}
os.putenv("IDF_TARGET", IDF_TARGET)

command = args.command
if args.perf_profile:
    if IDF_TARGET != "esp32p4" or not args.target.startswith(("esp32-p4-", "esp32-p4x-")):
        parser.error("--perf-profile requires a P4 or P4X board")
    if command == "profile":
        parser.error("Use --perf-profile profiling with build-img or run. The profile command uses function tracing.")
    args.release_build = True
if "psx" in args.apps and IDF_TARGET != "esp32p4":
    parser.error("psx requires an ESP32-P4 target")
apps = DEFAULT_APPS.split() if "all" in args.apps else args.apps
apps = [app for app in PROJECT_APPS.keys() if app in apps] # Ensure ordering and uniqueness

try:
    if command in ["clean", "release"]:
        print("=== Step: Cleaning ===\n")
        for app in apps:
            clean_app(app)

    if command in ["build", "build-fw", "build-img", "release", "run", "profile", "install"]:
        print("=== Step: Building ===\n")
        for app in apps:
            build_app(app, args.target, command == "profile", args.no_networking,
                      command == "release" or args.release_build, args.perf_profile)

    if command in ["build-fw", "release"]:
        print("=== Step: Packing ===\n")
        if FW_FORMAT in ["odroid", "esplay"]:
            fw_file = ("%s_%s_%s.fw" % (PROJECT_NAME, PROJECT_VER, args.target)).lower()
            build_image(apps, fw_file, FW_FORMAT, args.fatsize, args.target, PROJECT_VER)
        else:
            print("Device doesn't support fw format, try build-img!")

    if command in ["build-img", "pack-img", "release", "install"]:
        print("=== Step: Packing ===\n")
        img_file = ("%s_%s_%s.img" % (PROJECT_NAME, PROJECT_VER, args.target)).lower()
        if args.perf_profile:
            img_file = os.path.join(os.path.dirname(build_dir(apps[0])), img_file)
        build_image(apps, img_file, IDF_TARGET, args.fatsize, args.target, PROJECT_VER)

    if command in ["install"]:
        print("=== Step: Flashing entire image to device ===\n")
        # Should probably show a warning here and ask for confirmation...
        flash_image(img_file, args.port, args.baud)

    if command in ["flash", "run", "profile"]:
        print("=== Step: Flashing ===\n")
        try: os.unlink("partitions.bin")
        except: pass
        for app in apps:
            flash_app(app, args.port, args.baud)

    if command in ["monitor", "run", "profile"]:
        print("=== Step: Monitoring ===\n")
        monitor_app(apps[0] if len(apps) else "none", args.port)

    print("All done!")

except KeyboardInterrupt as e:
    exit("\n")

except Exception as e:
    exit(f"\nTask failed: {e}")
