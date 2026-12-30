#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Packs RomM's platform icons into assets/icons.pak.

  python3 tools/make_icons.py <romm checkout>/frontend/assets/platforms assets/icons.pak

Only needed when the icons change: the .pak is checked in. Needs Pillow.
Layout: "RMI1", u32 count, count * { char slug[40]; u32 offset; u32 length }, then PNG files.
"""
import io, struct, sys
from pathlib import Path
from PIL import Image

SIZE = 176
# RomM platform slugs (current and older servers) that share another system's icon.
ALIAS = {
    "gamecube": "ngc", "gc": "ngc", "famicom": "nes", "superfamicom": "sfam", "super-famicom": "sfam", "snes-msu1": "snes",
    "ps": "psx", "ps1": "psx", "playstation": "psx", "playstation-2": "ps2", "megadrive": "md", "genesis-slash-megadrive": "genesis",
    "dreamcast": "dc", "mastersystem": "sms", "sega-master-system": "sms", "gg": "gamegear", "game-gear": "gamegear",
    "sega-cd": "segacd", "sega-32x": "sega32", "sega-saturn": "saturn", "sg-1000": "sg1000",
    "pcengine": "pce", "turbografx16--1": "tg16", "turbografx-16-slash-pc-engine": "tg16", "turbografx-16-slash-pc-engine-cd": "turbografx-cd", "pcenginecd": "pcecd",
    "neogeo": "neogeoaes", "neo-geo": "neogeoaes", "neo-geo-aes": "neogeoaes", "neo-geo-mvs": "neogeomvs", "atari-lynx": "lynx", "atari-jaguar": "jaguar",
    "virtual-boy": "virtualboy", "nintendo-64": "n64", "nintendo-ds": "nds", "nintendo-switch": "switch", "nsw": "switch", "switch2": "switch-2", "ns2": "switch-2",
    "vita": "psvita", "playstation-vita": "psvita", "pc": "win", "windows": "win", "atari-2600": "atari2600", "atari-7800": "atari7800", "atari-5200": "atari5200",
    "zx-spectrum": "zxs", "commodore-64": "c64", "wonderswan-color": "wonderswan-color", "pokemini": "pokemon-mini",
}
SKIP = {"pinball", "nes-underground", "n64-underground", "amazon-alexa", "airconsole"}

def main(src, dst):
    src, icons = Path(src), {}
    for p in sorted(src.glob("*.ico")):
        slug = p.stem.lower()
        if slug in SKIP or " " in slug or len(slug) > 39: continue
        im = Image.open(p).convert("RGBA")
        box = im.getbbox()
        if not box: continue
        im = im.crop(box); im.thumbnail((SIZE, SIZE), Image.LANCZOS)          # trimmed, so every icon fills its space
        q = im.quantize(192, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE); b = io.BytesIO(); q.save(b, "PNG", optimize=True)
        icons[slug] = b.getvalue()
    for a, t in ALIAS.items():
        if a not in icons and t in icons: icons[a] = icons[t]
    names = sorted(icons); off = 8 + 48 * len(names); head = b"RMI1" + struct.pack("<I", len(names)); body = b""; seen = {}
    for n in names:
        d = icons[n]
        if d not in seen: seen[d] = off + len(body); body += d
        head += n.encode().ljust(40, b"\0") + struct.pack("<II", seen[d], len(d))
    Path(dst).write_bytes(head + body); print(f"{len(names)} slugs, {len(seen)} icons, {len(head + body) / 1024:.0f} KB")

if __name__ == "__main__": main(*sys.argv[1:3])
