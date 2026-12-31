# Launcher artwork

The [theme renderer](../../tools/theme_artwork.py) defines the system icons,
wordmarks, color treatments and backgrounds. The [asset builder](../../tools/theme_assets.py)
rasterizes the SVG templates with resvg and validates the resulting PNGs.

The source illustrations were generated with ImageGen.

- `playstation.png` shows the CD console on the default and Art Book Next PlayStation tabs.
- `valley.png` provides the landscape for those themes.
- `classic-background.png` is the circuit illustration for Classic.
- `coast.png` is the sample album cover in the README's media player capture.
- [The Retro-Go banner](../retro-go-hero.png) is the README illustration.

Launcher assets use 320×240 backgrounds, 46×50 icons and 272×24 banners.
The RGB565 renderer uses pure magenta as its transparency key. The exporter
thresholds edge coverage before compositing the key so the icons and lettering
stay clean on the handheld display.

```sh
python -m pip install -r requirements-tools.txt
python tools/theme_assets.py --check
python tools/gen_images.py --output build/sdcard-assets
```

Use `--complete` to add missing artwork and refresh the 160×120 theme previews.
Use `--refresh` to replace all bundled artwork, including older aliases, with
the current designs. The [gallery](../../themes/PREVIEW.html) shows representative
library previews. The [README](../../README.md) shows host-rendered screens.

Copy `build/sdcard-assets/retro-go/` to the SD root. The release SD archive
includes the same theme files.
