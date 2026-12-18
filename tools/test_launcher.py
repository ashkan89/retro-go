"""Run launcher navigation, bookmark and framebuffer checks on the host."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "launcher/main"
CORE = ROOT / "components/retro-go"


def section(path, start, end):
    source = path.read_text(encoding="utf-8")
    first = source.index(start)
    return source[first:source.index(end, first)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--preview", type=Path, help="Save RGB565 framebuffer samples")
    args = parser.parse_args()
    compiler = [args.cc] + (["cc"] if Path(args.cc).stem == "zig" else [])
    gui = APP / "gui.c"
    core = CORE / "rg_gui.c"
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "rg_system.h").write_text('#include "rg_gui.h"\n#include "rg_storage.h"\n')
        code = section(CORE / "rg_utils.c", "int rg_utf8_decode(", "size_t rg_utf8_encode(")
        code += "#define gui renderer\n"
        code += section(core, "typedef struct", "static void gui_update_geometry(")
        code += section(core, "void rg_gui_copy_buffer(", "void rg_gui_draw_battery_icon(")
        code += "#undef gui\n"
        code += section(gui, "#define SCROLLBAR_GUTTER", "#define SETTING_SELECTED_TAB")
        code += section(gui, "void gui_set_status(", "void gui_update_theme(")
        code += section(gui, "bool gui_resize_list(", "static rg_image_t *fit_image(")
        code += section(gui, "static void draw_scrim(", "void gui_redraw(")
        code += section(gui, "void gui_draw_background(", "void gui_set_preview(")
        code += section(APP / "bookmarks.c", "static int book_find(", "static void book_load(")
        code += section(CORE / "rg_utils.c", "typedef struct rg_bucket_s", "void *rg_alloc(")
        apps = APP / "applications.c"
        code += section(apps, "#define ROM_CACHE_MAGIC", "/**\n * Distinct folders")
        code += section(apps, "static bool romcache_load(", "/**\n * Read just the entry count")
        (folder / "production.h").write_text(code, encoding="utf-8")
        exe = folder / "launcher.exe"
        subprocess.run(compiler + ["-std=gnu11", "-Wall", "-Werror", "-Wno-unused-but-set-variable", "-UNDEBUG",
                                   "-I", str(folder), "-I", str(APP), "-I", str(CORE),
                                   str(ROOT / "tools/tests/launcher_host.c"), "-lm", "-o", str(exe)], check=True)
        if args.preview:
            args.preview.mkdir(parents=True, exist_ok=True)
        subprocess.run([str(exe)] + (["preview"] if args.preview else []), cwd=args.preview or folder, check=True)


if __name__ == "__main__":
    main()
