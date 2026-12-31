"""Small-scale launcher art. The firmware treats magenta as transparent."""
from functools import lru_cache
import base64
from html import escape
from pathlib import Path

ART = Path(__file__).resolve().parents[1] / "assets/theme-art"
KEY = "#ff00ff"
INK = "#11182b"
WHITE = "#f5f7fc"

# Each palette uses its own visual language and wordmark treatment.
STYLES = {
    "Art Book Next": ("valley", "Segoe UI", 18, 600),
    "base": ("lines", "Arial", 18, 700),
    "basic": ("circuit", "Consolas", 18, 700),
    "box": ("boxes", "Georgia", 17, 700),
    "classic": ("classic", "Trebuchet MS", 18, 700),
    "clean": ("waves", "Segoe UI", 18, 600),
    "comicbook": ("comic", "Impact", 19, 700),
    "default": ("valley", "Segoe UI", 19, 700),
    "GBZ": ("grid", "Consolas", 18, 700),
    "noir": ("noir", "Georgia", 17, 700),
    "pixel": ("pixels", "Consolas", 18, 700),
    "Superlopez": ("sunset", "Trebuchet MS", 18, 700),
    "tv": ("tv", "Arial", 18, 700),
}
ALIASES = {"Commic Book": "comicbook", "Super Lopez": "Superlopez"}
EXTRA = {"ngp": "Neo Geo Pocket", "c64": "Commodore 64", "odroid": "ODROID-GO"}
COLORS = {
    "nes": "#fa5c5d", "snes": "#9e85f3", "gb": "#afe781", "gbc": "#46ceed",
    "gba": "#9d88fe", "gw": "#fcaa4d", "sms": "#eb6f57", "gg": "#4fa8fd",
    "md": "#42d0e8", "pce": "#ff6766", "col": "#ffc045", "lnx": "#f9954c",
    "spectrum": "#fc6d47", "msx": "#57c5ed", "psx": "#ac9cf7", "doom": "#fe674a",
    "a26": "#ff9c50", "a78": "#ff6d8d", "favorite": "#ffd44e", "recent": "#5ae1d7",
    "mediaplayer": "#e18ffc", "browser": "#66bdff", "collections": "#76dca3",
    "themes": "#fe9bb9", "ngp": "#84d0fc", "odroid": "#64cffb", "c64": "#ca996d",
}


def rgb(value):
    number = int(value, 16)
    if len(value) == 6:
        return ((number >> 11) * 255 // 31, ((number >> 5) & 63) * 255 // 63, (number & 31) * 255 // 31)
    return ((number >> 16) & 255, (number >> 8) & 255, number & 255)


def css(value):
    return "#%02x%02x%02x" % rgb(value)


def rect(x, y, w, h, fill, radius=0):
    return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{radius}" fill="{fill}"/>'


def dot(x, y, r, fill):
    return f'<circle cx="{x}" cy="{y}" r="{r}" fill="{fill}"/>'


def color_key(body, width, height):
    # Threshold coverage before compositing. The RGB565 renderer keys out
    # pure magenta, so partially covered pixels would leave a pink fringe.
    mask = ('<defs><filter id="key" x="0" y="0" width="100%" height="100%" '
            'color-interpolation-filters="sRGB"><feComponentTransfer>'
            '<feFuncA type="discrete" tableValues="0 1"/>'
            '</feComponentTransfer></filter></defs>')
    return (mask + rect(0, 0, width, height, KEY)
            + '<g filter="url(#key)">' + body + '</g>')


def path(d, fill, stroke="none", width=1):
    return f'<path d="{d}" fill="{fill}" stroke="{stroke}" stroke-width="{width}"/>'


def pad(x, y, scale=1):
    return (f'<g transform="translate({x} {y}) scale({scale})">'
            + path("M-1.6-5H1.6V-1.6H5V1.6H1.6V5H-1.6V1.6H-5V-1.6H-1.6Z", INK)
            + dot(0, 0, 1.1, "#526381") + "</g>")


def screen(x, y, w, h, color):
    return (rect(x, y, w, h, INK, 2) + rect(x+2, y+2, w-4, h-4, color, 1)
            + path(f"M{x+2} {y+h-3}l{w*.32} -{h*.32} {w*.18} {h*.18} "
                   f"{w*.21} -{h*.21} {w*.29-4} {h*.35}Z", "#26394b")
            + dot(x+w*.72, y+h*.3, 1.4, WHITE))


def device(tab, color):
    """Draw the device or utility in a common 46 by 50 coordinate space."""
    if tab in ("gb", "gbc", "odroid"):
        shell = "#e2dfd9" if tab == "gb" else color
        return (rect(9, 3, 28, 44, shell, 4) + screen(12, 6, 22, 19, color)
                + pad(17, 33, .86) + dot(30, 30, 2.5, "#9b254e") + dot(26, 34, 2.5, "#9b254e")
                + path("M17 41h4m2 0h4m3-2v4m2-4v4m2-4v4", "none", INK, 1.3))
    if tab in ("gba", "gg", "lnx", "ngp", "gw"):
        shell = color if tab in ("gba", "gw") else "#505b6f"
        if tab == "gw":
            return (rect(2, 12, 42, 26, "#f7bb5d", 3) + rect(3, 14, 40, 22, "#ef6350", 2)
                    + screen(12, 15, 22, 20, "#acbe8b") + pad(7, 26, .7)
                    + dot(38, 23, 2.1, INK) + dot(39, 29, 2.1, INK))
        shape = "M8 10H38Q45 10 45 18V32Q45 41 38 41H8Q1 41 1 32V18Q1 10 8 10Z"
        if tab == "lnx":
            shape = "M1 12H45V38H1Z"
        return (path(shape, shell) + screen(12, 14, 22, 22, color) + pad(7, 25, .77)
                + dot(39, 22, 2.7, WHITE) + dot(38, 29, 2.7, WHITE)
                + rect(5, 15, 4, 2, color) + rect(37, 15, 4, 2, INK)
                + path("M5 34h4m27 0h5", "none", INK, 1.4))
    if tab == "psx":
        return (rect(3, 8, 40, 33, "#d9dfeb", 4) + rect(3, 34, 40, 7, "#99a4bf", 2)
                + dot(23, 21, 12.5, "#67738c") + dot(23, 21, 11, "#eaf0ff")
                + path("M23 10A11 11 0 0 1 34 21L23 21Z", color)
                + dot(23, 21, 4, INK) + dot(23, 21, 1.6, WHITE)
                + dot(8, 30, 3, "#66758b") + dot(38, 30, 3, "#66758b")
                + rect(9, 36, 11, 3, INK, 1) + rect(26, 36, 11, 3, INK, 1))
    if tab in ("spectrum", "msx", "c64"):
        shell = {"spectrum": "#3a4355", "msx": "#acb8cb", "c64": "#e2bd8d"}[tab]
        keys = "".join(rect(5+i*4.15, 21+j*4.2, 3.25, 3.15, INK, .5)
                       for i in range(9) for j in range(3))
        stripes = "".join(path(f"M{29+i*3} 18l5-7h3l-5 7Z", c)
                          for i, c in enumerate(("#fa5b52", "#ffe764", "#50cc83", "#68bfff")))
        return (rect(1, 9, 44, 31, shell, 3) + rect(4, 12, 23, 5, INK, 1)
                + stripes + keys + rect(12, 34, 22, 3, INK, 1))
    if tab in ("a26", "a78", "col"):
        shell = "#ba7850" if tab == "a26" else "#56637c"
        return (path("M7 10H39L45 35H1Z", "#384356") + rect(1, 34, 44, 6, shell, 2)
                + rect(12, 12, 22, 6, INK, 1) + rect(15, 14, 16, 2, color)
                + path("M9 23h28M8 26h30M7 29h32", "none", INK, 1.8)
                + rect(5, 35, 8, 3, INK, 1) + rect(32, 35, 8, 3, INK, 1))
    if tab == "nes":
        return (rect(2, 10, 42, 30, "#d7dce4", 3) + rect(2, 27, 42, 13, "#9099ae", 2)
                + rect(8, 14, 25, 10, "#a2a9b9", 1) + rect(34, 10, 6, 17, INK)
                + rect(5, 31, 6, 3, color) + rect(13, 31, 6, 3, WHITE)
                + rect(25, 31, 7, 5, INK) + rect(34, 31, 7, 5, INK))
    if tab == "snes":
        return (rect(3, 9, 40, 32, "#c8d1df", 5) + rect(8, 13, 30, 17, "#8f99ad", 2)
                + rect(12, 16, 22, 4, INK, 1) + rect(10, 23, 6, 7, color)
                + rect(30, 23, 6, 7, color) + rect(9, 34, 12, 4, INK, 1)
                + rect(25, 34, 12, 4, INK, 1))
    if tab == "md":
        return (rect(2, 9, 42, 32, "#39475c", 4) + dot(23, 23, 14, INK)
                + dot(23, 23, 11, "#4e5f75") + rect(12, 19, 22, 5, INK, 2)
                + rect(4, 13, 4, 7, color) + dot(39, 16, 2, "#fa6667")
                + rect(7, 35, 12, 4, INK, 1) + rect(27, 35, 12, 4, INK, 1))
    if tab in ("sms", "pce"):
        return (rect(2, 11, 42, 28, "#e6e7eb" if tab == "pce" else "#45516a", 3)
                + rect(7, 14, 32, 12, INK, 2) + rect(10, 17, 26, 6, "#9ba5bb")
                + rect(3, 27, 40, 3, color) + rect(7, 33, 10, 3, INK, 1)
                + rect(31, 33, 8, 3, INK, 1))
    if tab == "doom":
        return (path("M6 18L12 6 20 11H26L34 6 40 18 37 32 30 39H16L9 32Z", color)
                + path("M9 18L21 23 17 28 10 26ZM37 18L25 23 29 28 36 26Z", INK)
                + path("M16 31H30V38H16Z", INK) + path("M20 32v6m6-6v6", "none", WHITE, 2))
    if tab == "favorite":
        return path("M23 3L29 17 44 18 33 29 36 44 23 36 10 44 13 29 2 18 17 17Z", color)
    if tab == "recent":
        return (dot(23, 25, 19, color) + dot(23, 25, 15, INK)
                + path("M23 13V26L32 31", "none", WHITE, 3) + dot(23, 25, 2.4, WHITE))
    if tab == "mediaplayer":
        return (path("M15 36V12L39 6V31M15 19L39 13", "none", color, 4)
                + dot(10, 36, 7, color) + dot(34, 31, 7, color))
    if tab in ("browser", "collections"):
        folder = path("M2 12H17L21 17H44V40H2Z", color) + rect(2, 22, 42, 18, WHITE, 2)
        return folder + (rect(7, 26, 13, 10, color, 1) + rect(25, 26, 13, 10, color, 1)
                         if tab == "collections" else rect(8, 28, 25, 3, color, 1))
    if tab == "themes":
        return (path("M23 5C-4 5-3 45 22 45C31 45 24 32 36 32C50 32 46 5 23 5Z", color)
                + dot(12, 17, 4, "#ffcb79") + dot(23, 13, 4, "#3dbfcf")
                + dot(34, 19, 4, "#9d72e9") + dot(11, 29, 4, "#e64e6d") + dot(21, 35, 4, INK))
    raise ValueError(tab)


@lru_cache
def illustration(name):
    data = base64.b64encode((ART / (name + ".png")).read_bytes()).decode()
    return f'<image width="320" height="240" xlink:href="data:image/png;base64,{data}"/>'


def backdrop(style, tab, bg, accent, color):
    body = rect(0, 0, 320, 240, bg)
    if style == "valley" and tab == "psx":
        return body + illustration("playstation")
    if style in ("valley", "classic"):
        body += illustration("valley" if style == "valley" else "classic-background")
        if style == "valley":
            body += '<g opacity=".14">' + rect(0, 0, 320, 240, accent) + '</g>'
    elif style in ("boxes", "pixels", "grid", "comic"):
        size = {"boxes": 34, "pixels": 14, "grid": 20, "comic": 9}[style]
        pattern = (dot(size/2, size/2, 2.2, accent) if style == "comic" else
                   rect(1, 1, size-2, size-2, accent if style != "grid" else bg, 2)
                   + path(f"M0 {size}V0H{size}", "none", accent, .8))
        body += (f'<defs><pattern id="tile" patternUnits="userSpaceOnUse" width="{size}" height="{size}">'
                 + pattern + '</pattern></defs><g opacity=".09">' + rect(0, 0, 320, 240, "url(#tile)") + "</g>")
    elif style == "circuit":
        body += '<g opacity=".34">' + "".join(
            path(f"M{i} 240v-{i%47+32}l25-25V{i%39+16}", "none", accent, 1.1)
            + dot(i+25, i%39+16, 3, accent) for i in range(8, 320, 29)) + "</g>"
    elif style == "waves":
        body += '<g opacity=".25">' + "".join(
            path(f"M0 {y}Q95 {y-52} 180 {y-2}T320 {y-34}", "none", accent, 1.6)
            for y in range(160, 290, 8)) + "</g>"
    elif style == "tv":
        body += '<g opacity=".21">' + "".join(
            rect(i*46, 0, 45, 240, c) for i, c in enumerate(
                ("#e2e1e5", "#ffdb70", "#78f6e2", "#65ef88", "#f68edd", "#d7556a", "#7896ff"))) + "</g>"
    elif style == "sunset":
        body += '<g opacity=".4">' + dot(248, 146, 82, accent) + "".join(
            rect(0, y, 320, 4, bg) for y in range(145, 240, 9)) + "</g>"
    elif style == "noir":
        body += '<g opacity=".23">' + path("M0 0H75L265 240H120Z", accent) + "</g>"
    else:
        body += '<g opacity=".14">' + "".join(
            path(f"M{i} 0L{i+190} 240", "none", accent, 2) for i in range(-160, 320, 18)) + "</g>"
    # The carousel sits in the middle. Keep the focal point below and to the right.
    body += '<g opacity=".17">' + dot(258, 180, 81, color) + dot(258, 180, 70, bg) + "</g>"
    body += '<g opacity=".52" transform="translate(200 119) scale(2.45)">' + device(tab, color) + "</g>"
    return body


def artwork(kind, tab, config, folder, label=None, preview=False):
    style, family, size, weight = STYLES.get(ALIASES.get(folder, folder), STYLES["default"])
    pal = config["dialog"]
    bg, accent, fg = map(css, (config["launcher_1"]["background"], pal["accent"], pal["foreground"]))
    color = COLORS[tab]
    if style in ("noir", "lines", "grid", "waves", "circuit", "sunset", "classic"):
        color = accent
    if kind == "logo":
        tile = ""
        if style in ("boxes", "comic", "pixels", "tv"):
            tile += rect(0, 2, 46, 46, css(pal["surface"]), 6 if style != "pixels" else 0)
        if style in ("valley", "classic", "sunset", "waves", "noir", "grid", "circuit", "lines"):
            tile += '<g opacity=".4">' + dot(23, 25, 21, accent) + '</g>' + dot(23, 25, 19, bg)
        body = tile + device(tab, color)
        return body if preview else color_key(body, 46, 50)
    if kind == "banner":
        label = label or EXTRA.get(tab, tab.upper())
        if style in ("comic", "pixels", "grid", "tv"):
            label = label.upper()
        if len(label) > 20:
            size -= 2
        if style == "comic":
            label = label.replace(" ", " ")
        marker = path("M1 4H5V20H1Z", accent) + path("M7 4H9V20H7Z", color)
        wordmark = (f'<text x="15" y="18" font-family="{family}, DejaVu Sans, sans-serif" '
                    f'font-size="{size}" font-weight="{weight}" fill="{fg}">{escape(label)}</text>')
        return color_key(marker + wordmark, 272, 24)
    return backdrop(style, tab, bg, accent, color)
