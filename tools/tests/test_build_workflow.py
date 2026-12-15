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
        for target in sorted(p.name for p in targets.iterdir() if p.name.startswith(prefixes)):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                (root / "tools").mkdir()
                shutil.copy2(ROOT / "rg_tool.py", root)
                for tool in ("mkfw.py", "release.py"):
                    shutil.copy2(ROOT / "tools" / tool, root / "tools")
                target_dir = root / "components/retro-go/targets" / target
                shutil.copytree(ROOT / "components/retro-go/targets" / target, target_dir)
                for app in ("factory", "launcher", "retro-core", "prboom-go",
                            "gwenesis", "fmsx", "retro-legacy", "gbsp"):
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
                    app = Path.cwd().name
                    build = Path("build")
                    build.mkdir(exist_ok=True)
                    size = {"factory": 0x88000, "retro-core": 0x2c2e90}.get(app, 0x80000)
                    if os.environ["BUILD_TARGET"] == "esp32-s3-n8r2-ili9341":
                        # The 95% layout exceeds 8 MiB after offset alignment.
                        size = {"factory": 0x88000, "launcher": 0x170001,
                                "retro-core": 0x108000, "prboom-go": 0xf5000,
                                "gwenesis": 0x118000, "fmsx": 0xd0000,
                                "retro-legacy": 0x190000}[app]
                    payload = bytearray(size)
                    payload[0] = 0xE9
                    struct.pack_into("<I", payload, 32, 0xABCD5432)
                    version = os.environ["PROJECT_VER"].encode()
                    payload[48:48 + len(version)] = version
                    (build / (app + ".bin")).write_bytes(payload)
                    (build / "bootloader").mkdir(exist_ok=True)
                    (build / "bootloader/bootloader.bin").write_bytes(b"\\xe9\\x00")
                    '''))
                compiler.chmod(0o755)
                env = dict(os.environ, IDF_PATH=idf.as_posix(), BUILD_TARGET=target,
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
                    binary_size = (root / app / "build" / f"{app}.bin").stat().st_size
                    usage = 99 if fallback or app == parts[-1][0] else 95
                    self.assertEqual(offset % 0x10000, 0)
                    self.assertEqual(slot_size % 0x1000, 0)
                    self.assertLessEqual(binary_size * 100, slot_size * usage)
                    self.assertGreater(binary_size * 100, (slot_size - 0x1000) * usage)


if __name__ == "__main__":
    unittest.main()
