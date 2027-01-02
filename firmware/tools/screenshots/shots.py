#!/usr/bin/env python3
"""Documentation screenshots, reproducible: one command, every UI image.

    tools/screenshots/shots.py                    # the images the site uses → docs/img
    tools/screenshots/shots.py --all              # every screen, web (EN+FR) and device
    tools/screenshots/shots.py --only web --out /tmp/shots

Web UI: the real API (`pixfrog_api_host --demo`, a show-sized setup kept
alive) in headless Chromium (Playwright), one PNG per screen and language, and
the Live screen with a second box that goes along, then on one stage with it.
Device: the SDL emulator (NV3007 and ST7789 builds) walked to each screen.

Needs: build/tests/harness/pixfrog_api_host, tools/emulator/build*/pixfrog_emu
(cmake builds of tests/ and tools/emulator), `pip install playwright pillow`
and `python3 -m playwright install chromium`.
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
FIRMWARE_DIR = os.path.dirname(os.path.dirname(HERE))
API_HOST = os.path.join(FIRMWARE_DIR, "build", "tests", "harness", "pixfrog_api_host")
EMULATORS = {
    "nv3007": os.path.join(FIRMWARE_DIR, "tools", "emulator", "build", "pixfrog_emu"),
    "st7789": os.path.join(FIRMWARE_DIR, "tools", "emulator", "build.st7789", "pixfrog_emu"),
}

# What the site and the docs show, per UI language (index-{en,fr}.html,
# docs/PATCH.md, docs/SHOW_CONTROL.md, docs/HARDWARE.md); --all takes every screen below.
SITE_WEB    = {"en": {"dashboard", "channels", "scenes", "effects", "profiles", "channel-control", "control",
                      "stage", "live", "live-boxes", "one-stage", "line", "groups", "triggers"},
               "fr": {"dashboard", "scenes", "live"}}
SITE_DEVICE = {("nv3007", "home")}

# Web screens: (file stem, nav target, optional element to click before the shot).
# Those of LIT are taken with LOOK playing.
WEB = [
    ("dashboard", "dashboard", None),
    ("scenes", "scenes", '[data-scene-row="8"]'),  # the one that crosses the stage
    ("effects", "effects", '[data-fx-row="8"]'),
    ("palettes", "palettes", None),
    ("fseq", "fseq", None),
    ("channels", "channels", None),
    ("groups", "groups", None),
    # An output driven by its fixtures' profiles, in the fixture patch.
    ("channel-control", "fixpatch", '#fixpatch-list-mount [data-chan="6"]'),
    ("pixpatch", "pixpatch", None),
    ("autopatch", "patch", None),
    ("auto", "auto", None),
    ("maint", "maint", None),
    ("profiles", "profiles", '[data-pf-row="2"]'),
    ("control", "control", None),
    ("line", "line", None),
    ("network", "network", None),
    ("system", "system", None),
    ("stage", "stage", None),
    ("live", "live", None),
    ("triggers", "live", '[data-lv-tune="triggers"]'),  # their block alone, being edited
]
TALL = {"live": 1290}  # the height of the window, for the ones that are longer
# POST /api/show of the demo's rig: its Fire from the floor up to the truss, in
# the palette Sunset, and in Ice on its bars.
LIT = {"stage", "live", "groups", "triggers"}
LOOK = [{"scene": 4, "set": {"palette": 13, "across": "sweep", "turn": 270}},
        {"groups": [0], "set": {"palette": 11}}]

# Device screens: (file stem, menu path from HOME — one cursor per level).
DEVICE = [
    ("home", []),
    ("menu", [0]),
    ("channel", [0, 1, 0]),  # Rig → output 1
    ("scenes", [0, 0, 4]),  # Show → Scenes
    ("control", [0, 3, 2]),  # DMX → Control uni
]
DEVICE_SEED = [
    "set chan 0 1 1 300", "set chan 1 1 3 300", "set chan 2 2 5 144", "set chan 3 4 7 120",
    "set chan 4 6 9 240", "set chan 5 3 11 50", "set chan 6 1 13 512", "set chan 7 0 15 10",
    "set net connected", "set ip 192.168.2.50", "set fps 60", "set cpu 24 41", "set pkts 1843200",
    "set global web 1", "set global sacn 1",
] + [f"set active {c}" for c in (0, 1, 2, 3, 6)]


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Box:
    """A simulated box with the demo's rig, for as long as the `with` lasts."""

    def __init__(self, port, *args):
        self.port, self.url = port, f"http://127.0.0.1:{port}"
        self.host = subprocess.Popen([API_HOST, "--port", str(port), "--demo", *args],
                                     stdout=subprocess.DEVNULL)

    def __enter__(self):
        for _ in range(50):
            try:
                urllib.request.urlopen(self.url + "/api/status", timeout=0.2)
                break
            except OSError:
                time.sleep(0.1)
        return self

    def __exit__(self, *_):
        self.host.terminate()
        self.host.wait()

    def post(self, path, body):
        urllib.request.urlopen(urllib.request.Request(
            self.url + path, data=json.dumps(body).encode(), method="POST",
            headers={"Content-Type": "application/json"}))


def shoot_web(out, langs, every):
    from playwright.sync_api import sync_playwright

    if not os.path.exists(API_HOST):
        sys.exit(f"missing {API_HOST} — cmake --build build/tests --target pixfrog_api_host")

    def snap(page, stem, lang, only=None):
        path = os.path.join(out, f"web-{stem}{'' if lang == 'en' else '-' + lang}.png")
        (page.locator(only) if only else page).screenshot(path=path)
        print("wrote", os.path.relpath(path, FIRMWARE_DIR))

    def shoot_screens(browser, lang):
        with Box(free_port()) as box:
            box.post("/api/global", {"lang": 1 if lang == "fr" else 0})
            page = browser.new_page(viewport={"width": 1440, "height": 900})
            page.goto(box.url + "/")
            page.wait_for_selector("[data-screen-title]")
            time.sleep(8)  # status polls: live numbers and the sparklines filled
            for stem, nav, action in WEB:
                if not every and stem not in SITE_WEB[lang]:
                    continue
                if stem in LIT:
                    for command in LOOK:
                        box.post("/api/show", command)
                page.set_viewport_size({"width": 1440, "height": TALL.get(stem, 900)})
                page.locator(f'div[data-nav="{nav}"]').click()
                if action:
                    page.locator(action).first.click()
                # Transitions settle, and the fade to LOOK.
                time.sleep(2.5 if stem in LIT else 0.6)
                snap(page, stem, lang, '[data-b="triggers"]' if stem == "triggers" else None)
            page.close()

    def shoot_boxes(browser, lang):
        a, b = free_port(), free_port()
        with Box(b, "--mac", "30eda0000002") as rack_b, \
                Box(a, "--mac", "30eda0000001", "--peer", f"Rack B,{b},30eda0000002,0") as rack_a:
            for box, name in ((rack_a, "Rack A"), (rack_b, "Rack B")):
                box.post("/api/global", {"short_name": name, "lang": 1 if lang == "fr" else 0,
                                         "follow_live": box is rack_b})
            for command in LOOK:
                rack_a.post("/api/show", command)
            page = browser.new_page(viewport={"width": 1440, "height": 900})
            page.goto(rack_a.url + "/#live")
            page.locator(".lv-plan-h button", has_text="Rack B").click()  # its stage, along
            time.sleep(3)
            snap(page, "live-boxes", lang)
            page.locator('[data-lv-act="stop"]').click()
            page.locator('[data-lv-rig^="one:"]').click()  # …then on this one
            page.locator('[data-lv-act="scene:8"]').click()
            time.sleep(3)
            snap(page, "one-stage", lang)
            page.close()

    def shoot_v2(browser, lang):
        """What only the V2 shield has: a RibBit line found."""
        with Box(free_port(), "--v2") as box:
            box.post("/api/global", {"lang": 1 if lang == "fr" else 0})
            box.post("/api/channel/0", {"protocol": "RibBit", "clock_hz": 8000000})
            box.post("/api/ribbit/detect", {"output": 0})
            time.sleep(1)
            page = browser.new_page(viewport={"width": 1440, "height": 900})
            page.goto(box.url + "/")
            page.locator('div[data-nav="channels"]').click()
            time.sleep(0.6)
            snap(page, "ribbit", lang)
            page.close()

    with sync_playwright() as pw:
        browser = pw.chromium.launch(args=["--no-proxy-server"])
        for lang in langs:
            shoot_screens(browser, lang)
            if every or {"live-boxes", "one-stage"} & SITE_WEB[lang]:
                shoot_boxes(browser, lang)
            if every:
                shoot_v2(browser, lang)
        browser.close()


def shoot_device(out, every):
    from PIL import Image

    sys.path.insert(0, os.path.join(FIRMWARE_DIR, "tools", "emulator"))
    from crawl import Emu, goto  # noqa: E402

    for panel, binary in EMULATORS.items():
        if not every and all(p != panel for p, _ in SITE_DEVICE):
            continue
        if not os.path.exists(binary):
            print(f"skip {panel}: no emulator at {os.path.relpath(binary, FIRMWARE_DIR)}")
            continue
        emu = Emu(binary)
        try:
            for c in DEVICE_SEED:
                emu.cmd(c)
            for stem, path in DEVICE:
                if not every and (panel, stem) not in SITE_DEVICE:
                    continue
                goto(emu, path)
                bmp = os.path.join(out, f".{panel}-{stem}.bmp")
                emu.shot(bmp)
                png = os.path.join(out, f"ui-{panel}-{stem}.png")
                Image.open(bmp).convert("RGB").save(png, optimize=True)
                os.remove(bmp)
                print("wrote", os.path.relpath(png, FIRMWARE_DIR))
        finally:
            emu.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", default=os.path.join(FIRMWARE_DIR, "..", "docs", "img"))
    ap.add_argument("--only", choices=["web", "device"])
    ap.add_argument("--lang", choices=["en", "fr"], help="web UI language (default both)")
    ap.add_argument("--all", action="store_true", help="every screen, not just the site's")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    if args.only != "device":
        shoot_web(args.out, [args.lang] if args.lang else ["en", "fr"], args.all)
    if args.only != "web":
        shoot_device(args.out, args.all)


if __name__ == "__main__":
    main()
