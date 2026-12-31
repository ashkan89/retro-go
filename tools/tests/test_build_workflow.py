"""Run the Actions packaging script, substituting only ESP-IDF compilation."""
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import textwrap
import unittest


ROOT = Path(__file__).resolve().parents[2]


class BuildWorkflowTests(unittest.TestCase):
    def test_default_apps_produce_valid_release_images(self):
        bash = shutil.which("bash")
        if os.name == "nt" and shutil.which("git"):
            git_bash = Path(shutil.which("git")).resolve().parents[1] / "bin/bash.exe"
            if git_bash.is_file():
                bash = str(git_bash)
        if not bash:
            self.skipTest("The Actions build step requires bash")

        workflow = (ROOT / ".github/workflows/build-images.yml").read_text()
        block = re.search(
            r"(?m)^      - name: Build complete image with factory updater\n"
            r"(?:        .*\n)*?        run: \|\n((?:          .*\n)+)", workflow)
        self.assertIsNotNone(block, "Missing firmware build step")
        script = textwrap.dedent(block[1])
        targets = ROOT / "components/retro-go/targets"
        prefixes = ("esp32-p4-", "esp32-p4x-", "esp32-s3-n8r2-", "esp32-s3-n16r8-")
        cases = [(p.name, "performance") for p in targets.iterdir() if p.name.startswith(prefixes)]
        cases.extend((target, "profiling") for target, _ in cases.copy()
                     if target.startswith(("esp32-p4-", "esp32-p4x-")) and target.endswith("-ili9488"))
        for target, profile in sorted(cases):
            with self.subTest(target=target, profile=profile), tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                (root / "tools").mkdir()
                shutil.copy2(ROOT / "rg_tool.py", root)
                for tool in ("mkfw.py", "release.py"):
                    shutil.copy2(ROOT / "tools" / tool, root / "tools")
                (root / "tools/performance").mkdir()
                for tool in ("firmware.py", "sdkconfig.profiling"):
                    shutil.copy2(ROOT / "tools/performance" / tool, root / "tools/performance")
                target_dir = root / "components/retro-go/targets" / target
                shutil.copytree(ROOT / "components/retro-go/targets" / target, target_dir)
                for app in ("factory", "launcher", "retro-core", "prboom-go",
                            "gwenesis", "fmsx", "retro-legacy", "gbsp", "psx"):
                    (root / app).mkdir()

                idf = root / "idf"
                (idf / "tools").mkdir(parents=True)
                (idf / "export.sh").write_text('export PATH="$IDF_PATH/tools:$PATH"\n')
                compiler = idf / "tools/idf.py"
                compiler.write_text(textwrap.dedent('''\
                    #!/usr/bin/env python3
                    import os
                    from pathlib import Path
                    import struct
                    import sys
                    app = Path.cwd().name
                    build = Path(sys.argv[sys.argv.index("-B") + 1]) if "-B" in sys.argv else Path("build")
                    build.mkdir(parents=True, exist_ok=True)
                    size = {"factory": 0x88000, "retro-core": 0x2c2e90}.get(app, 0x80000)
                    if os.environ["BUILD_TARGET"] == "esp32-s3-n8r2-ili9341":
                        # The 95% layout exceeds 8 MiB after offset alignment.
                        size = {"factory": 0x88000, "launcher": 0x170001,
                                "retro-core": 0x108000, "prboom-go": 0xf5000,
                                "gwenesis": 0x118000, "fmsx": 0xd0000,
                                "retro-legacy": 0x190000}[app]
                    payload = bytearray(size)
                    payload[0] = 0xE9
                    if "-B" in sys.argv:
                        p4x = os.environ["BUILD_TARGET"].startswith("esp32-p4x-")
                        revisions = (301, 399) if p4x else (100, 199)
                        struct.pack_into("<HxHH", payload, 12, 0x12, *revisions)
                        config = Path(os.environ["SDKCONFIG_DEFAULTS"]).read_text()
                        config += f"\\nCONFIG_ESP32P4_REV_MIN_FULL={revisions[0]}\\nCONFIG_ESP32P4_REV_MAX_FULL={revisions[1]}\\n"
                        config += f"CONFIG_SPIRAM_SPEED={250 if p4x else 200}\\nCONFIG_CACHE_L2_CACHE_LINE_SIZE=64\\n"
                        if "-DRG_PERF_PROFILE=1" in sys.argv:
                            config += "CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y\\n"
                            payload[128:139] = b"RG-PERF v=1"
                        (build / "sdkconfig").write_text(config)
                        clock = "port/esp32p4" if p4x else "esp-idf-patch/v5.5.5"
                        (build / "build.ninja").write_text(clock + "/rtc_clk.c.obj:")
                        (build / (app + ".elf")).touch()
                    struct.pack_into("<I", payload, 32, 0xABCD5432)
                    version = os.environ["PROJECT_VER"].encode()
                    payload[48:48 + len(version)] = version
                    (build / (app + ".bin")).write_bytes(payload)
                    (build / "bootloader").mkdir(exist_ok=True)
                    (build / "bootloader/bootloader.bin").write_bytes(payload[:24])
                    '''))
                compiler.chmod(0o755)
                size_tool = idf / "tools/riscv32-esp-elf-size"
                size_tool.write_text("#!/bin/sh\necho '.iram0.text 1024 0'\n")
                size_tool.chmod(0o755)
                env = dict(os.environ, IDF_PATH=idf.as_posix(), BUILD_TARGET=target, BUILD_PROFILE=profile,
                           PROJECT_VER="0.0.0", PROJECT_NAME="Retro-Go")
                env["PATH"] = str(Path(sys.executable).parent) + os.pathsep + env["PATH"]
                result = subprocess.run([bash, "-eo", "pipefail", "-c", script],
                                        cwd=root, env=env, capture_output=True, text=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertNotIn("WARNING: File larger than partition", result.stdout)
                self.assertNotIn("WARNING: Incorrect alignment", result.stdout)
                fallback = target == "esp32-s3-n8r2-ili9341"
                self.assertEqual("Using 99% app partition targets" in result.stdout, fallback)
                image = (root / f"retro-go_0.0.0_{target}.img").read_bytes()
                p4 = target.startswith(("esp32-p4-", "esp32-p4x-"))
                if p4:
                    directory = root / "build/performance" / target / profile
                    self.assertTrue((directory / "report.json").is_file())
                    self.assertEqual(image, (directory / f"retro-go_0.0.0_{target}.img").read_bytes())
                n8r2 = target.startswith("esp32-s3-n8r2-")
                self.assertLessEqual(len(image), (8 if n8r2 else 16) << 20)
                parts = []
                for entry in range(0x8000, 0x8c00, 32):
                    magic, kind, _, offset, size, label, _ = struct.unpack_from("<2sBBII16sI", image, entry)
                    if magic != b"\xaa\x50":
                        break
                    if kind == 0:
                        parts.append((label.rstrip(b"\0").decode(), offset, size))
                self.assertEqual(parts[0][1], 0x10000)
                self.assertEqual(parts[1][1], 0xa0000 if n8r2 else 0x110000)
                for app, offset, slot_size in parts:
                    build = directory / app if p4 else root / app / "build"
                    binary_size = (build / f"{app}.bin").stat().st_size
                    usage = 99 if fallback or app == parts[-1][0] else 95
                    self.assertEqual(offset % 0x10000, 0)
                    self.assertEqual(slot_size % 0x1000, 0)
                    self.assertLessEqual(binary_size * 100, slot_size * usage)
                    self.assertGreater(binary_size * 100, (slot_size - 0x1000) * usage)


if __name__ == "__main__":
    unittest.main()
