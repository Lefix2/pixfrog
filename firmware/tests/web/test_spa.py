"""Browser tests of the embedded SPA against the real API.

Each test launches tests/web/api_host (the firmware's web_config handlers
compiled for the host, fresh factory state) and drives the page with
Playwright/Chromium, then checks the device state through the same API.

    python3 -m pytest tests/web -q
    PIXFROG_API_HOST=path/to/pixfrog_api_host python3 -m pytest tests/web

Needs `pip install pytest playwright && python3 -m playwright install chromium`.
"""
import json
import os
import random
import re
import socket
import subprocess
import sys
import time
import urllib.request

import pytest
from playwright.sync_api import expect, sync_playwright

FIRMWARE_DIR = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HOST_BIN = os.environ.get(
    "PIXFROG_API_HOST", os.path.join(FIRMWARE_DIR, "build", "tests", "harness", "pixfrog_api_host"))


def free_ports(n):
    """Below the ports the system gives to clients: no connection of a test that
    runs beside this one can take one before the box does."""
    ports = set()
    while len(ports) < n:
        with socket.socket() as s:
            port = random.randrange(20000, 32000)
            try:
                s.bind(("127.0.0.1", port))
                ports.add(port)
            except OSError:
                pass
    return list(ports)


class Device:
    def __init__(self, *args, port=None):
        self.port = port or free_ports(1)[0]
        self.url = f"http://127.0.0.1:{self.port}"
        self.proc = subprocess.Popen([HOST_BIN, "--port", str(self.port), *args],
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        for _ in range(100):
            try:
                urllib.request.urlopen(self.url + "/api/status", timeout=0.5)
                return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("api host did not start")

    def get(self, path):
        with urllib.request.urlopen(self.url + path, timeout=5) as r:
            return json.loads(r.read())

    def post(self, path, body):
        req = urllib.request.Request(self.url + path, data=json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=5) as r:
            return json.loads(r.read())

    def post_raw(self, path, body):
        """POST, the answer's bytes as they came."""
        req = urllib.request.Request(self.url + path, data=json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.read()

    def close(self):
        self.proc.terminate()
        self.proc.wait(timeout=5)


@pytest.fixture(scope="session")
def browser():
    if not os.path.exists(HOST_BIN):
        pytest.skip(f"api host not built: {HOST_BIN}")
    with sync_playwright() as p:
        # The names of the boxes → this machine: the alias the hub tests open,
        # and an address a browser does not take for a secure one (Live's MIDI).
        b = p.chromium.launch(args=["--host-resolver-rules=MAP *.local 127.0.0.1"])
        yield b
        b.close()


@pytest.fixture
def device(request):
    marker = request.node.get_closest_marker("device_args")
    d = Device(*(marker.args if marker else ()))
    yield d
    d.close()


@pytest.fixture
def page(browser, device):
    ctx = browser.new_context(viewport={"width": 1440, "height": 900})
    pg = ctx.new_page()
    errors = []
    pg.on("pageerror", lambda e: errors.append(str(e)))
    pg.goto(device.url + "/")
    expect(pg.locator("[data-screen-title]")).to_have_text("Dashboard")
    yield pg
    ctx.close()
    assert not errors, f"JavaScript errors: {errors}"


def nav(page, screen):
    page.locator(f'div[data-nav="{screen}"]').click()


def save(page):
    page.locator('[data-action="save"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("saved")


def drag(page, handle, target):
    """Pointer drag from a grip to the centre of another element."""
    expect(handle).to_be_visible()  # a list re-rendered after a save has no box yet
    expect(target).to_be_visible()
    hb, tb = handle.bounding_box(), target.bounding_box()
    page.mouse.move(hb["x"] + hb["width"] / 2, hb["y"] + hb["height"] / 2)
    page.mouse.down()
    page.mouse.move(tb["x"] + tb["width"] / 2, tb["y"] + tb["height"] / 2, steps=8)
    page.mouse.up()

def test_the_details_are_in_bubbles(page, device):
    """A field has a short name; what there is to know of it is behind its i."""
    nav(page, "channels")
    bubble, i = page.locator("#pf-tip"), page.locator('label[for="s-refresh"] .tip')
    expect(bubble).to_be_hidden()
    i.hover()
    expect(bubble).to_contain_text("Common to the 8 outputs")
    page.locator("[data-screen-title]").hover()
    expect(bubble).to_be_hidden()
    i.click()  # a tap keeps it, until a click elsewhere, a second one or Escape
    page.locator("[data-screen-title]").hover()
    expect(bubble).to_be_visible()
    page.keyboard.press("Escape")
    expect(bubble).to_be_hidden()

    # Inside the label of a switch, the i is not the switch; at the edge, it stays in the page.
    nav(page, "network")
    on = page.locator("#a-follow").is_checked()
    page.locator('label:has(#a-follow) .tip').click()
    expect(bubble).to_be_visible()
    expect(bubble).to_contain_text("drive this one over Art-Net")
    assert page.locator("#a-follow").is_checked() == on
    box, width = bubble.bounding_box(), page.evaluate("innerWidth")
    assert box["x"] >= 0 and box["x"] + box["width"] <= width

    # Each screen says what it is in a line, no paragraph of help in the page; in French too.
    screens = page.locator("aside [data-nav]").evaluate_all("(all) => all.map((e) => e.dataset.nav)")
    for lang, text in ((0, "Front view"), (1, "Vue de face")):
        device.post("/api/global", {"lang": lang})
        page.reload()
        for screen in screens:
            nav(page, screen)
            assert len(page.locator("[data-screen-sub]").inner_text()) <= 90, screen
            for hint in page.locator(f'[data-screen="{screen}"] .hint:visible').all_inner_texts():
                assert len(hint) <= 110, (screen, hint)
        nav(page, "stage")
        page.locator("#pf-head-tip").hover()
        expect(bubble).to_contain_text(text)


# ── dashboard ────────────────────────────────────────────────────────────────

# The sidebar: five groups, every screen in its group, each one opening.
@pytest.mark.device_args("--v2")
def test_the_menu_is_grouped_by_job(page):
    groups = page.evaluate("""() => { const out = []; let cur = [''];
        for (const el of document.querySelector('aside').children) {
          if (el.hasAttribute('data-nav')) { if (cur.length === 1 && !out.length) out.push(cur); cur.push(el.getAttribute('data-nav')); }
          else if (el.hasAttribute('data-i18n')) { cur = [el.getAttribute('data-i18n')]; out.push(cur); }
        }
        return out; }""")
    # The dashboard and the desk on their own, then the groups in the order a rig is built:
    # each screen only refers to what sits above it.
    assert groups == [
        ["", "dashboard", "live"],
        ["RIG", "channels", "stage", "groups"],
        ["LOOKS", "effects", "palettes", "scenes"],
        ["DMX", "control", "profiles", "fixpatch", "pixpatch", "patch"],  # the blocks' order, auto-patch last
        ["PLAYBACK", "fseq", "auto"],
        ["TOOLS", "line"],
        ["SETTINGS", "network", "system", "maint"]]
    titles = {"auto": "Automations", "fixpatch": "Fixture patch", "pixpatch": "Pixel patch", "maint": "Maintenance",
              "channels": "Outputs", "control": "Control universe", "line": "Line calculator"}
    for g in groups:
        for screen in g[1:]:
            nav(page, screen)
            expect(page.locator(f'[data-screen="{screen}"]')).to_be_visible()
            if screen in titles:
                expect(page.locator("[data-screen-title]")).to_have_text(titles[screen])
    # What moved is where the tree says: startup, fades and signal loss
    # together; firmware and backup under maintenance; the frame rate with the
    # outputs; the DMX address with the patch.
    for screen, ids in (("auto", ["s-boot", "pl-auto", "s-fade", "a-fsmode"]),
                        ("maint", ["ota-file", "restore-file", "d-logs", "d-chans"]),  # telemetry and logs too
                        ("channels", ["s-refresh", "cd-on", "cd-proto", "cd-gaps", "cd-pix"]),
                        ("pixpatch", ["cd-pixmap", "cd-pack", "cd-uni", "cd-dmx"]),
                        ("fixpatch", ["cd-fixctl", "cd-funi", "cd-fdmx"]),
                        ("system", ["s-lang", "s-bright", "s-home"])):
        for i in ids:
            assert page.evaluate(
                "(a) => document.getElementById(a[1]).closest('[data-screen]').getAttribute('data-screen') === a[0]",
                [screen, i]), f"#{i} is not on the {screen} screen"


def test_dashboard_shows_the_channels(page):
    expect(page.locator("#dash-chan-mount > div")).to_have_count(8)
    expect(page.locator('[data-live="chan-count"]')).to_contain_text("/ 1")


# ── scenes ───────────────────────────────────────────────────────────────────

def test_add_rename_and_delete_a_scene(page, device):
    nav(page, "scenes")
    rows = page.locator("[data-scene-row]")
    expect(rows).to_have_count(8)
    page.locator('[data-action="scene-add"]').click()
    expect(rows).to_have_count(9)
    name = page.locator("[data-sc-name]")
    name.fill("From test")
    save(page)
    assert device.get("/api/config")["scenes"][8]["name"] == "From test"

    page.locator('[data-action="scene-del"]').click()
    page.locator("[data-modal-confirm]").click()
    expect(rows).to_have_count(8)
    assert len(device.get("/api/config")["scenes"]) == 8


def test_a_name_with_accents_is_kept_as_typed(page, device):
    """The box counts a name in bytes, and an accent takes two."""
    nav(page, "scenes")
    page.locator('[data-scene-row="0"]').click()
    name = page.locator("[data-sc-name]")
    name.fill("Forêt enchantée")  # 15 characters, 17 bytes
    expect(name).to_have_value("Forêt enchant")
    name.press("End")
    name.press_sequentially("és")  # the accent does not fit any more, the s does
    expect(name).to_have_value("Forêt enchants")
    expect(page.locator('[data-scene-row="0"]')).to_contain_text("Forêt enchants")
    save(page)
    assert device.get("/api/config")["scenes"][0]["name"] == "Forêt enchants"

    # The name of the box is in every live message: a browser closes the link on
    # one that is not UTF-8.
    device.post("/api/global", {"short_name": "Grand théâtre été"})  # 17 characters, 21 bytes
    assert device.get("/api/status")["name"] == "Grand théâtre "
    live = page.evaluate("""() => new Promise(done => { let n = 0; const w = new WebSocket(location.origin.replace('http', 'ws') + '/api/ws');
        w.onclose = e => done(e.code); w.onmessage = m => { if (typeof m.data === 'string' && ++n === 2) done(JSON.parse(m.data).name); }; })""")
    assert live == "Grand théâtre "


def test_drag_a_scene_to_reorder_the_list(page, device):
    nav(page, "scenes")
    first = device.get("/api/config")["scenes"][0]["name"]
    drag(page, page.locator('[data-scene-row="0"] [data-srow-grip]'),
         page.locator('[data-scene-row="3"]'))
    expect(page.locator('[data-scene-row="3"]')).to_contain_text(first)
    time.sleep(0.3)
    assert device.get("/api/config")["scenes"][3]["name"] == first


def test_scene_parts_play_on_everything_on_groups_and_in_layers(page, device):
    nav(page, "scenes")
    expect(page.locator("[data-pt-row]")).to_have_count(1)  # the default: one effect everywhere
    expect(page.locator("[data-pt-add], [data-pt-place]")).to_have_count(0)  # no group: nowhere else to play
    device.post("/api/groups", {"groups": [{"name": "Top", "members": [[0, 0]]}, {"name": "Floor", "members": [[1, 0]]}]})
    page.reload()
    nav(page, "scenes")
    page.locator('[data-pt-add="0"]').click()  # the next place that is free
    expect(page.locator("[data-pt-row]")).to_have_count(2)
    expect(page.locator('[data-pt-place="1"]')).to_have_value("0")
    page.locator('[data-pt-fx="1"]').select_option("2")
    page.locator('[data-pt-mode="1"]').select_option("step")
    # A layer over it, that adds its light to what is under.
    page.locator("[data-ly-add]").click()
    page.locator('[data-pt-add="1"]').click()
    page.locator('[data-pt-place="2"]').select_option("1")
    page.locator('[data-pt-fx="2"]').select_option("-1")
    page.locator('[data-ly-blend="1"]').select_option("add")
    page.locator('[data-ly-level="1"]').fill("60")
    save(page)
    sc = device.get("/api/config")["scenes"][0]
    own = {"palette": -1, "reverse": False, "phaser_only": False}
    assert [{k: v for k, v in p.items() if k not in own} for p in sc["parts"]] == [
        {"group": -1, "layer": 0, "effect": 0, "fixture_mode": "each"},
        {"group": 0, "layer": 0, "effect": 2, "fixture_mode": "step"},
        {"group": 1, "layer": 1, "effect": -1, "fixture_mode": "each"}]
    assert sc["layers"] == [{"blend": "cover", "level": 100}, {"blend": "add", "level": 60}]
    # Two parts on one place: the one that had it takes the other's.
    page.locator('[data-pt-place="1"]').select_option("-1")
    save(page)
    assert [p["group"] for p in device.get("/api/config")["scenes"][0]["parts"]] == [0, -1, 1]

    page.locator('[data-pt-del="0"]').click()
    save(page)
    assert [(p["group"], p["layer"]) for p in device.get("/api/config")["scenes"][0]["parts"]] == [(-1, 0), (1, 1)]


def test_scene_fixture_mode(page, device):
    nav(page, "scenes")
    page.locator("[data-pt-mode]").first.select_option("mirror")
    save(page)
    assert device.get("/api/config")["scenes"][0]["parts"][0]["fixture_mode"] == "mirror"


def _swatch(loc):
    """The computed background of a swatch, as the browser paints it."""
    return loc.evaluate("(e) => getComputedStyle(e).background")


def test_a_scene_part_plays_in_the_colours_of_a_palette(page, device):
    nav(page, "scenes")
    colours = page.locator('[data-pt-colors="0"]')
    expect(colours).to_contain_text("Its own")
    colours.click()
    pads = page.locator("[data-pop] .pad")
    expect(pads).to_have_count(17)  # the effect's own, then the pool
    page.locator('[data-pop] [data-pp-pick="0"]').click()  # Red
    expect(colours).to_contain_text("Red")
    assert "rgb(255, 0, 0)" in _swatch(page.locator('[data-scene-row="0"] span').nth(2))
    page.keyboard.press("Escape")
    expect(page.locator("[data-pop]")).not_to_be_visible()
    save(page)
    assert device.get("/api/config")["scenes"][0]["parts"][0]["palette"] == 0

    # New colours: a palette of the pool, made from what the part shows,
    # edited in place.
    colours.click()
    page.locator("[data-pp-new]").click()
    name = page.locator("[data-pop] [data-pal-name]")
    expect(name).to_have_value("Warm white")  # the scene's name
    name.fill("Mine")
    page.locator('[data-pop] [data-col="0"]').click()
    type_in(page.locator("[data-cp-panel] [data-whl-hex]"), "112233")
    page.locator("[data-cp-close]").click()
    page.locator("[data-pp-back]").click()
    expect(page.locator('[data-pp-pick="16"]')).to_have_class(re.compile(r"\bon\b"))
    page.locator("[data-pop-close]").click()
    expect(colours).to_contain_text("Mine")
    save(page)
    cfg = device.get("/api/config")
    assert cfg["palettes"][16] == {"name": "Mine", "colors": ["#112233"]}
    assert cfg["scenes"][0]["parts"][0]["palette"] == 16
    # Played, it is what the outputs show; a rainbow makes its own colours.
    page.locator('[data-pt-fx="0"]').select_option("2")
    expect(page.locator('[data-pt-colors="0"]')).to_be_disabled()


def test_the_palettes_and_the_solid_colours(page, device):
    nav(page, "palettes")
    solid, many = page.locator("#col-list-mount [data-pal-row]"), page.locator("#pal-list-mount [data-pal-row]")
    expect(solid).to_have_count(10)
    expect(many).to_have_count(6)
    page.locator('[data-action="col-add"]').click()
    expect(solid).to_have_count(11)
    page.locator("[data-pal-name]").first.fill("From test")
    # Its wheel is there: by number in RGB, in HSV, by its hex code.
    num = lambda k: page.locator(f'[data-screen="palettes"] [data-whl-n="{k}"]')
    hexa = page.locator('[data-screen="palettes"] [data-whl-hex]')
    type_in(hexa, "ff8800")
    assert [num(k).input_value() for k in "rghsv"] == ["255", "136", "32", "100", "100"]
    type_in(num("v"), "50")
    expect(hexa).to_have_value(re.compile("^(80|7f)4[34]00$", re.I))
    type_in(num("b"), "255")
    expect(hexa).to_have_value(re.compile("^(80|7f)4[34]ff$", re.I))
    type_in(hexa, "ff8800")
    save(page)
    assert device.get("/api/config")["palettes"][16] == {"name": "From test", "colors": ["#ff8800"]}
    # A second colour: it is a palette.
    page.locator('[data-cols="pal16"] [data-col-add]').click()
    expect(solid).to_have_count(10)
    expect(many).to_have_count(7)
    page.locator('[data-whl-preset="#001eff"]').first.click()  # the list's own colours are the presets
    save(page)
    assert device.get("/api/config")["palettes"][16]["colors"] == ["#ff8800", "#001eff"]

    # A scene and a trigger play in it: dragged, they follow; deleted, refused.
    device.post("/api/scene/0", {"parts": [{"effect": 0, "palette": 16}]})
    device.post("/api/trigger/0", {"palette": 16})
    page.reload()
    nav(page, "palettes")
    drag(page, page.locator('[data-pal-row="16"] [data-prow-grip]'), page.locator('[data-pal-row="12"]'))
    expect(page.locator('[data-pal-row="12"]')).to_contain_text("From test")
    until(lambda: device.get("/api/config")["scenes"][0]["parts"][0]["palette"] == 12, "the scene follows")
    assert device.get("/api/config")["triggers"][0]["palette"] == 12
    page.locator('[data-pal-row="12"]').click()
    expect(page.locator("[data-pal-users]")).to_contain_text("Scenes: 1")
    expect(page.locator("[data-pal-users]")).to_contain_text("Triggers: 1")
    page.locator('[data-action="pal-del"]').click()
    expect(page.locator("[data-modal-confirm]")).not_to_be_visible()
    page.locator('[data-action="pal-dup"]').click()
    expect(many).to_have_count(8)
    expect(page.locator("[data-pal-users]")).to_contain_text("Not used yet")
    page.locator('[data-action="pal-del"]').click()
    page.locator("[data-modal-confirm]").click()
    expect(many).to_have_count(7)


# ── effects ──────────────────────────────────────────────────────────────────

def test_add_rename_duplicate_and_delete_an_effect(page, device):
    nav(page, "effects")
    rows = page.locator("[data-fx-row]")
    expect(rows).to_have_count(8)
    page.locator('[data-action="fx-add"]').click()
    expect(rows).to_have_count(9)
    page.locator("[data-fx-name]").fill("From test")
    save(page)
    assert device.get("/api/config")["effects"][8]["name"] == "From test"
    expect(page.locator("[data-fx-users]")).to_contain_text("No scene plays this effect")

    page.locator('[data-action="fx-dup"]').click()
    expect(rows).to_have_count(10)
    fx = device.get("/api/config")["effects"]
    assert fx[9]["name"] == "From test copy" and fx[9]["colors"] == fx[8]["colors"]

    page.locator('[data-action="fx-del"]').click()
    page.locator("[data-modal-confirm]").click()
    expect(rows).to_have_count(9)

    # An effect a scene plays stays: the scenes would lose their look.
    page.locator('[data-fx-row="1"]').click()
    expect(page.locator("[data-fx-users]")).to_contain_text("Played by scene 2")
    page.locator('[data-action="fx-del"]').click()
    expect(page.locator("[data-modal-confirm]")).not_to_be_visible()
    assert len(device.get("/api/config")["effects"]) == 9


def test_effect_preview_plays_what_the_box_draws(page, device):
    nav(page, "effects")
    px = "(function(){var c=document.querySelector('canvas[data-fx-preview]');" \
         "var d=c.getContext('2d').getImageData(0,0,c.width,1).data;return [c.width].concat(Array.from(d));})()"

    def strip():
        d = page.evaluate(px)
        return d[0], [tuple(d[1 + i * 4:4 + i * 4]) for i in range(d[0])]

    def wait_for(pred):
        for _ in range(60):
            n, leds = strip()
            if pred(n, leds):
                return n, leds
            time.sleep(0.05)
        raise AssertionError(f"preview never matched: {strip()}")

    # Effect 1 is the factory warm white: every LED of the strip shows it.
    n, leds = wait_for(lambda n, leds: leds[0] == (255, 180, 110))
    assert n == 60 and set(leds) == {(255, 180, 110)}
    # Edited, not saved: the preview follows, the box keeps its effect.
    page.locator("[data-fx-pvpal]").select_option("0")  # tried in Red
    wait_for(lambda n, leds: set(leds) == {(255, 0, 0)})
    page.locator("[data-fx-gen]").select_option("2")  # rainbow
    wait_for(lambda n, leds: len(set(leds)) > 10)
    assert device.get("/api/config")["effects"][0]["generator"] == 0
    page.locator("[data-fx-pvpal]").select_option("-1")
    page.locator('[data-fx-row="1"]').click()  # the factory chase: it moves
    _, first = wait_for(lambda n, leds: (255, 255, 255) in leds and (0, 0, 0) in leds)
    wait_for(lambda n, leds: leds != first and (255, 255, 255) in leds)
    page.locator("[data-fx-pvsize]").select_option("144")
    wait_for(lambda n, leds: n == 144)


def test_the_page_draws_as_the_firmware_does(page, device):
    """engine.wasm is the box's own drawing code, committed compiled: for every
    generator and a phaser, its run of LEDs is the firmware's, byte for byte.
    A failure after a change in dmx_logic.h means it needs a rebuild
    (components/web_config/engine/build.sh)."""
    page.evaluate("() => { window.e = window.pfEngine(); return window.e.load(); }")
    looks = [{"generator": g, "colors": ["#ff2200", "#00ff66", "#2244ff"], "speed": 90, "param": 3}
             for g in range(11)]
    looks.append({"generator": 0, "colors": ["#ffffff"], "speed": 0,
                  "phaser": {"wave": "ramp_down", "rate": 40, "spread": 64, "width": 128, "low": 10,
                             "attack": 20, "decay": 60, "reverse": True},
                  "matricks": {"block": 2, "groups": 3, "wings": 2}, "invert": True})
    key = 0
    for look in looks:
        for t in (0, 1234, 20000):
            key += 1
            ours = page.evaluate("([fx, t, key]) => { e.effect(fx); return Array.from(e.run(59, t, key)); }",
                                 [look, t, key])
            assert bytes(ours) == device.post_raw("/test/effect", {"effect": look, "pixels": 59, "t": t}), (look, t)


@pytest.mark.device_args("--demo")
def test_the_page_crosses_the_stage_as_the_firmware_does(page, device):
    """The same, for looks that run over the stage plan: what the page previews
    is what the box sends. Still looks, for the box has a clock of its own."""
    small_stage(device)
    device.post("/api/fseq/stop", {})
    device.post("/api/global", {"scene_fade_ms": 0})
    cfg = device.get("/api/config")
    page.evaluate("""async cfg => {
        window.e = window.pfEngine(); await e.load();
        e.rig(cfg.channels, cfg.groups); e.stage(cfg.stage);
        window.leds = new WebSocket(location.origin.replace('http', 'ws') + '/api/ws'); leds.binaryType = 'arraybuffer';
        leds.onmessage = m => { if (m.data instanceof ArrayBuffer && new Uint8Array(m.data)[0] === 76) window.sent = [...new Uint8Array(m.data)]; };
        await new Promise(ok => leds.onopen = ok); leds.send('leds 1'); }""", cfg)

    def still(generator, param=0, wave="none", block=0, wings=0):
        return {"generator": generator, "colors": ["#ff2200", "#00ff66", "#2244ff"], "speed": 0, "param": param,
                "phaser": {"wave": wave, "rate": 0, "spread": 40, "width": 0, "low": 10, "attack": 0, "decay": 0,
                           "reverse": False}, "matricks": {"block": block, "groups": 0, "wings": wings}}
    everywhere, right = {"group": -1}, {"group": 0}
    looks = [
        (still(2), dict(everywhere, across="sweep", turn=37)),
        (still(2, param=3), dict(everywhere, across="circles", x=30, y=200, reverse=True)),
        (still(1), dict(everywhere, across="radar", turn=200, x=128, y=1)),
        (still(0, wave="ramp_up"), dict(everywhere, across="sweep", turn=300, phaser_only=True, fixture_mode="mirror")),
        (still(1, block=3, wings=2), dict(right, across="circles", x=128, y=128)),
        (still(3, param=5), dict(everywhere, across="sweep", turn=65)),
        (still(3, wave="ramp_down", wings=2), dict(right, across="sweep", turn=200, reverse=True)),
    ]
    seen = set()
    for fx, part in looks:
        part = dict({"effect": 0, "palette": -1, "fixture_mode": "each", "reverse": False}, **part)
        device.post("/api/effect/0", dict(fx, name="Look"))
        device.post("/api/scene/0", {"name": "Across", "parts": [part]})
        device.post("/api/show", {"scene": None, "clear": True})
        device.post("/api/show", {"scene": 0})
        ours = page.evaluate("""([fx, p]) => { e.effect(fx); e.stop(); e.layer(0);
            e.play(0, p.group + 1, p.group + 1, p.fixture_mode, p.reverse, 1, p);
            return [...e.frame(0, 512)]; }""", [fx, part])
        # On a group: its bars alone, for a console plays on the others.
        there = slice(6 + 180, 6 + 360) if part["group"] == 0 else slice(None)
        assert max(ours[there][10:]) > 100, part  # it shows something
        until(lambda: (page.evaluate("window.sent") or [])[there] == ours[there], f"the box sends what the page draws of {part}")
        seen.add(bytes(ours))
    assert len(seen) == len(looks)


# ── the stage plan ───────────────────────────────────────────────────────────

def light(page, canvas):
    """The light on a stage canvas: [red, green, blue] summed over its lit pixels
    (an LED that is off is a dim grey), once it has been drawn."""
    return page.locator(canvas).evaluate("""c => { if (!c.width) return [0, 0, 0];
        const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data, s = [0, 0, 0];
        for (let i = 0; i < d.length; i += 4) { const m = Math.max(d[i], d[i + 1], d[i + 2]);
          if (m > 130 && !(d[i] === 63 && d[i + 1] === 212)) for (let k = 0; k < 3; k++) s[k] += d[i + k]; }
        return s; }""")


def until(pred, what="condition", timeout=5):
    end = time.time() + timeout
    while not pred():
        assert time.time() < end, f"never: {what() if callable(what) else what}"
        time.sleep(0.05)


def fixtures(*rows):
    """As the API has them: [first LED, count, reversed, profile] each, the rest as new."""
    return [{"first": r[0], "count": r[1], "reversed": bool((r + [0, 0])[2]), "brightness": 255, "wb": "#ffffff",
             "grouping": 1, "profile": (r + [0, 0])[3]} for r in rows]


def cell(page, fixture, key):
    """A cell of the table of an output's fixtures: row F1, F2, ... or "all", the selection's."""
    if fixture == "all":
        return page.locator(f'[data-ft="all"][data-k="{key}"]')
    row = page.locator(".ft-r").filter(has=page.get_by_role("checkbox", name=fixture, exact=True))
    return row.locator(f'[data-k="{key}"]')


def bars(device, output, count, leds):
    ch = device.get("/api/config")["channels"][output]
    body = {k: ch[k] for k in ("color_order", "universe_start", "dmx_start")}
    device.post(f"/api/channel/{output}", dict(body, protocol="WS2815", color_order="GRB", gaps=[],
                fixtures=fixtures(*([1 + leds * k, leds] for k in range(count)))))


def small_stage(device):
    """Four bars of 30 LEDs upright on output 1, a strip of 60 under them on
    output 2, a ring on output 3 down to the middle, nothing else; a group of the
    bars on the right."""
    for o in range(3, 8):
        device.post(f"/api/channel/{o}", {"protocol": "Off", "color_order": "GRB", "universe_start": 1, "dmx_start": 1,
                                          "gaps": [], "fixtures": fixtures([1, 10])})
    for o, (count, leds) in enumerate(((4, 30), (1, 60), (1, 48))):
        bars(device, o, count, leds)
        device.post(f"/api/channel/{o}", {"gamma_x10": 10})
    device.post("/api/groups", {"groups": [{"name": "Right", "members": [[0, 2], [0, 3]]}]})
    device.post("/api/stage", {"stage": [[0, k, "path", 0, 20 * k, 30, 20 * k, 0] for k in range(4)]
                               + [[1, 0, "path", 0, 0, 40, 60, 40], [2, 0, "ring", 0, 30, 10, 30, 20]]})


def arrow(page, canvas, flat=None):
    """The middle of what is drawn over a stage to turn or move a look that
    crosses it, in pixels of the page. `flat`: that of an arrow that lies, or
    stands, alone."""
    at = page.locator(canvas).evaluate("""c => { if (!c.width) return null;
        const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data, x = [], y = [];
        for (let i = 0; i < d.length; i += 4) if (d[i] === 63 && d[i + 1] === 212 && d[i + 2] === 99) {
          x.push(i / 4 % c.width); y.push(Math.floor(i / 4 / c.width)); }
        const r = c.getBoundingClientRect(), mid = v => v.length && (v.reduce((a, b) => Math.min(a, b)) + v.reduce((a, b) => Math.max(a, b))) / 2;
        const span = v => v.reduce((a, b) => Math.max(a, b)) - v.reduce((a, b) => Math.min(a, b));
        return x.length ? [r.left + mid(x) * r.width / c.width, r.top + mid(y) * r.height / c.height, span(x) > span(y)] : null; }""")
    return at[:2] if at and flat in (None, at[2]) else None


def pull(page, canvas, dx, dy):
    """Takes the arrow, or the point, by its middle, and leaves it that far."""
    page.locator(canvas).scroll_into_view_if_needed()
    page.locator(canvas).hover(position={"x": 3, "y": 3})  # off a row, that lights what it plays on
    page.wait_for_timeout(100)
    until(lambda: arrow(page, canvas), f"a look crosses {canvas}")
    x, y = arrow(page, canvas)
    page.mouse.move(x, y)
    page.mouse.down()
    page.mouse.move(x + dx, y + dy, steps=6)
    page.mouse.up()


def test_place_a_strip_on_the_stage_plan(page, device):
    nav(page, "stage")
    cv, panel = page.locator("#st-cv"), page.locator("#st-panel")
    expect(panel).to_contain_text("Nothing selected")
    # One strip: it is in the middle of the plan. A click picks it.
    cv.click()
    expect(panel).to_contain_text("Out 1 · F1 — 60 LED")
    page.locator('[data-st-num="x"]').fill("0")
    page.locator('[data-st-num="x"]').press("Enter")
    page.locator('[data-st-num="y"]').fill("0")
    page.locator('[data-st-num="y"]').press("Enter")
    page.locator('[data-st-num="deg"]').fill("90")
    page.locator('[data-st-num="deg"]').press("Enter")
    save(page)
    assert device.get("/api/config")["stage"] == [[0, 0, "path", 0, 0, 0, 0, -60]]  # up is less y

    # A shape keeps the strip where it is; undo takes it back.
    page.locator('[data-st="shape-ring"]').click()
    expect(page.locator('[data-st="shape-ring"]')).to_have_class(re.compile(r"\bon\b"))
    page.locator('[data-st-num="len"]').fill("20")
    page.locator('[data-st-num="len"]').press("Enter")
    save(page)
    assert device.get("/api/config")["stage"] == [[0, 0, "ring", 0, 0, -30, 0, -50]]
    page.locator('[data-st="undo"]').click()
    page.locator('[data-st="undo"]').click()
    expect(page.locator('[data-st="shape-line"]')).to_have_class(re.compile(r"\bon\b"))
    page.locator('[data-st="shape-grid"]').click()
    page.locator('[data-st-num="rows"]').fill("6")
    page.locator('[data-st-num="rows"]').press("Enter")
    page.locator('[data-st-num="snake"]').uncheck()
    save(page)
    item = device.get("/api/config")["stage"][0]
    assert item[2:4] == ["grid", 6 + 128] and item[6] - item[4] == 10 and item[9] - item[5] == 6

    # Dragged with the mouse, then thrown away.
    page.locator('[data-st="shape-line"]').click()
    save(page)
    was = device.get("/api/config")["stage"]
    box = cv.bounding_box()
    cx, cy = box["x"] + box["width"] / 2, box["y"] + box["height"] / 2
    page.keyboard.down("Alt")
    page.mouse.move(cx + 60, cy)
    page.mouse.down()
    page.mouse.move(cx + 60, cy + 90, steps=5)
    page.mouse.up()
    page.keyboard.up("Alt")
    expect(page.locator('[data-live="save-state"]')).to_contain_text("1 pending")
    assert float(page.locator('[data-st-num="y"]').input_value()) > was[0][5] + 3
    page.locator('[data-action="cancel"]').click()
    expect(page.locator('[data-live="save-state"]')).to_have_text("Changes dropped")
    expect(page.locator('[data-st-num="y"]')).to_have_value(str(was[0][5]))


def test_arrange_bars_and_make_a_group_of_them(page, device):
    bars(device, 0, 4, 30)
    page.reload()
    nav(page, "stage")
    page.locator("#st-cv").press("Control+a")
    panel = page.locator("#st-panel")
    expect(panel).to_contain_text("4 fixtures")
    page.locator('[data-st="arr-cols"]').click()
    save(page)
    plan = device.get("/api/config")["stage"]
    assert [it[:4] for it in plan] == [[0, k, "path", 0] for k in range(4)]
    for it in plan:  # standing, the data at the foot
        assert it[4] == it[6] and it[5] - it[7] == 30
    assert sorted({it[4] for it in plan}) == [it[4] for it in plan] and len({it[4] for it in plan}) == 4
    page.locator('[data-st="flip-h"]').click()  # the last bar is now on the left
    page.locator('[data-st="group"]').click()
    expect(page.locator("[data-screen-title]")).to_have_text("Groups")
    save(page)
    cfg = device.get("/api/config")
    assert cfg["groups"][0]["members"] == [[0, 3], [0, 2], [0, 1], [0, 0]]
    # The plan picks the members of a group too: one bar on the rig, in the
    # middle of the view.
    bars(device, 0, 1, 30)
    device.post("/api/stage", {"stage": []})
    device.post("/api/groups", {"groups": [{"name": "Solo", "members": []}]})
    page.reload()
    nav(page, "groups")
    page.locator("#grp-stage").click()
    save(page)
    assert device.get("/api/config")["groups"][0]["members"] == [[0, 0]]
    page.locator("#grp-stage").click()
    save(page)
    assert device.get("/api/config")["groups"][0]["members"] == []


@pytest.mark.device_args("--demo")
def test_a_scene_is_tried_on_the_stage_without_the_leds(page, device):
    device.post("/api/fseq/stop", {})
    device.post("/api/scenes/stop", {})
    nav(page, "scenes")
    page.locator('[data-scene-row="1"]').click()  # the chase, everywhere
    until(lambda: sum(light(page, "#sc-stage")) > 0, "the preview is lit")
    page.locator('[data-pt-fx="0"]').select_option("0")  # unsaved: the solid, in red
    page.locator('[data-pt-colors="0"]').click()
    page.locator('[data-pp-pick="0"]').click()
    page.keyboard.press("Escape")

    def red():
        r, g, b = light(page, "#sc-stage")
        return r > 100000 and g < r / 3 and b < r / 3
    until(red, "the preview is red")
    assert device.get("/api/status")["active_scene"] == -1  # nothing started
    # The outputs, then: dark, no scene plays.
    page.locator('[data-sc-view="out"]').click()
    until(lambda: sum(light(page, "#sc-stage")) == 0, "the outputs are dark")
    device.post("/api/scene/2/play", {})
    until(lambda: sum(light(page, "#sc-stage")) > 0, "the outputs play")


def test_a_scene_part_is_turned_on_the_stage(page, device):
    small_stage(device)
    device.post("/api/scene/1", {"name": "Chase", "parts": [{"effect": 1}]})
    page.reload()
    nav(page, "scenes")
    page.locator('[data-scene-row="1"]').click()
    spread, row = page.locator('[data-pt-mode="0"]'), page.locator('[data-pt-row="0"]')
    way = lambda k: row.locator(f'[data-pt-at="0"][data-k="{k}"]')
    said = lambda k: row.locator(f'.sl:has([data-k="{k}"]) .val-in')
    shape = lambda s: row.locator(f'[data-pt-across="0"][data-v="{s}"]')
    part = lambda: device.get("/api/config")["scenes"][1]["parts"][0]
    until(lambda: sum(light(page, "#sc-stage")) > 0, "the preview is lit")
    assert arrow(page, "#sc-stage") is None
    spread.select_option("stage")
    expect(shape("sweep")).to_have_class(LIT)
    expect(said("turn")).to_have_value(re.compile("^0°"))

    # The arrow keeps to the hand, and to an eighth of a turn when it is near one.
    pull(page, "#sc-stage", 2, 60)
    expect(way("turn")).to_have_value("90")
    pull(page, "#sc-stage", -50, -25)  # by its middle again: to there
    turned = int(way("turn").input_value())
    assert 198 < turned < 216
    expect(said("turn")).to_have_value(re.compile(f"^{turned}°"))
    save(page)
    assert part() == {"group": -1, "layer": 0, "effect": 1, "palette": -1, "fixture_mode": "each", "reverse": False,
                      "across": "sweep", "turn": turned, "x": 128, "y": 128, "phaser_only": False}
    type_in(said("turn"), "400")
    expect(way("turn")).to_have_value("40")
    row.locator("[data-pt-rev]").check()  # the other way round, and the arrow with it: it still follows the hand
    pull(page, "#sc-stage", 60, 0)
    expect(way("turn")).to_have_value("180")

    # The point of the others: to a corner of the stage, back to its middle.
    shape("circles").click()
    expect(way("turn")).to_have_count(0)
    pull(page, "#sc-stage", -600, -300)
    expect(way("x")).to_have_value("1")
    expect(way("y")).to_have_value("1")
    type_in(said("x"), "50 %")
    expect(way("x")).to_have_value("128")
    shape("radar").click()
    expect(way("turn")).to_have_value("180")
    save(page)
    assert {k: part()[k] for k in ("across", "turn", "x", "y", "reverse")} == \
        {"across": "radar", "turn": 180, "x": 128, "y": 1, "reverse": True}

    # Back on its fixtures, nothing of it is left.
    spread.select_option("chain")
    save(page)
    assert part() == {"group": -1, "layer": 0, "effect": 1, "palette": -1, "fixture_mode": "chain", "reverse": True}
    expect(row.locator(".pt-across")).to_have_count(0)


def test_the_phaser_alone_crosses_the_stage(page, device):
    small_stage(device)
    fx = device.get("/api/config")["effects"][1]
    device.post("/api/effect/1", dict(fx, phaser=dict(fx["phaser"], wave="sin", rate=20, spread=16)))
    device.post("/api/scene/1", {"name": "Chase", "parts": [{"effect": 1, "fixture_mode": "mirror"}]})
    page.reload()
    nav(page, "scenes")
    page.locator('[data-scene-row="1"]').click()
    mode, wave = page.locator('[data-pt-mode="0"]'), page.locator('[data-pt-wave="0"]')
    part = lambda: device.get("/api/config")["scenes"][1]["parts"][0]
    wave.select_option("stage")
    expect(mode).to_have_value("mirror")
    pull(page, "#sc-stage", 0, -60)
    mode.select_option("each")  # the pattern has its own way to spread
    expect(wave).to_have_value("stage")
    save(page)
    assert (part()["fixture_mode"], part()["across"], part()["turn"], part()["phaser_only"]) == ("each", "sweep", 270, True)
    mode.select_option("stage")  # both: one thing to set
    expect(wave).to_have_count(0)
    save(page)
    assert (part()["across"], part()["phaser_only"]) == ("sweep", False)
    # An effect without a phaser has none to send across; a fire burns upwards.
    page.locator('[data-pt-fx="0"]').select_option("4")
    mode.select_option("chain")
    expect(wave).to_have_count(0)
    page.locator('[data-pt-row="0"] [data-pt-del]').click()
    page.locator("[data-pt-add]").click()
    page.locator('[data-pt-fx="0"]').select_option("4")
    mode.select_option("stage")
    expect(page.locator('[data-pt-at="0"][data-k="turn"]')).to_have_value("270")


@pytest.mark.device_args("--demo")
def test_the_stage_alone_in_a_window(page, device):
    page.goto(device.url + "/?view=stage")
    expect(page.locator("aside")).to_be_hidden()
    until(lambda: sum(light(page, "#st-full-cv")) > 0, "the outputs show")
    box = page.locator("#st-full-cv").bounding_box()
    assert (box["width"], box["height"]) == (1440, 900)


def test_the_overview_shows_every_box_on_its_plan(browser):
    b = Device("--demo", "--mac", "30eda0000002")
    a = Device("--demo", "--mac", "30eda0000001", "--peer", f"Rack B,{b.port},30eda0000002,0")
    for d, name in ((a, "Rack A"), (b, "Rack B")):
        d.post("/api/global", {"short_name": name})
        d.post("/api/fseq/stop", {})
    ctx = browser.new_context(viewport={"width": 1440, "height": 900})
    try:
        pg = ctx.new_page()
        pg.goto(a.url + "/")
        pg.locator('#pf-fleet [data-tab="all"]').click()
        cards = pg.locator("#pf-hub .hub-card")
        expect(cards).to_have_count(2)
        for k in (0, 1):  # the box that served the page, then its sibling
            until(lambda: cards.nth(k).locator("canvas").count() == 1
                  and sum(light(cards.nth(k), "canvas")) > 0, f"card {k} is lit", 10)
    finally:
        ctx.close()
        a.close()
        b.close()


def test_a_line_is_worked_out_and_kept(page, device):
    """Fixtures on a supply and a cable. The sums are the ones of
    test_line_logic.cpp; nothing of it is saved in the box."""
    before = device.get("/api/config")
    nav(page, "line")
    say, load = page.locator("#ln-say"), page.locator("#ln-load")
    expect(page.locator("#ln-volts .on")).to_have_text("12 V")
    expect(page.locator("#ln-kind")).to_be_hidden()  # the V2 bars, with their shield
    page.locator("#ln-full").fill("24")
    page.locator("#ln-feeder").fill("3")
    expect(say).to_have_text("OK at 100 %")
    # 8 A in 3 m, then 6, 4 and 2 A in the three metres after it, at 19.5 mΩ/m.
    for text in ("96 W", "8.0 A", "≤ 20 A", "5.8 %", "11.3 V"):
        expect(load).to_contain_text(text)

    # The same watts: too much for the cable at 5 V, a quarter of the amps at 48 V.
    page.locator("#ln-volts button", has_text="5 V").first.click()
    expect(say).to_have_text(re.compile(r"OK up to \d+ %"))
    expect(page.locator("#ln-why")).to_have_text("At 100 %: voltage drop too high")
    page.locator("#ln-volts button", has_text="24 V").click()
    expect(load).to_contain_text("4.0 A")
    page.locator("#ln-volts button", has_text="48 V").click()
    expect(load).to_contain_text("2.2 A")  # with what its converters take

    page.locator("#ln-volts button", has_text="12 V").click()
    page.locator("#ln-count").fill("10")
    expect(page.locator("#ln-why")).to_contain_text("supply exceeded")
    page.locator("#ln-supply").fill("2000")
    page.locator("#ln-drop").fill("40")
    page.locator("#ln-full").fill("30")
    expect(page.locator("#ln-why")).to_have_text("At 100 %: cable current exceeded")
    # Nonsense is brought back within bounds.
    page.locator("#ln-count").fill("900")
    page.locator("#ln-count").blur()
    expect(page.locator("#ln-count")).to_have_value("64")
    page.locator("#ln-feeder").fill("500")
    expect(say).to_have_text("Too much even at 0 %")

    expect(page.locator('[data-live="save-state"]')).to_contain_text("saved")  # nothing to save
    page.reload()
    nav(page, "line")
    expect(page.locator("#ln-count")).to_have_value("64")
    expect(page.locator("#ln-drop")).to_have_value("40")
    assert device.get("/api/config") == before


def test_the_map_gives_the_copper_of_a_line(page):
    """Each cell: the smallest copper for its length and count, as the sums of
    the line say once there."""
    nav(page, "line")
    page.locator("#ln-supply").fill("400")
    cells = page.locator("#ln-map rect[data-ln-c]")
    expect(cells).to_have_count(320)
    at = lambda m, n: page.evaluate(
        "(a) => { const c = [...document.querySelectorAll('#ln-map rect[data-ln-c]')]"
        ".map((e) => e.dataset.lnC.split(',').map(Number)).find((c) => c[0] === a[0] && c[1] === a[1]); return c[2]; }",
        [m, n])
    copper = page.locator("#ln-wire option").all_text_contents()
    for m, n in ((1, 1), (6, 4), (14, 8), (20, 10)):
        need = at(m, n)
        page.locator(f'#ln-map rect[data-ln-c^="{m},{n},"]').click(force=True)
        expect(page.locator("#ln-feeder")).to_have_value(str(m))
        expect(page.locator("#ln-count")).to_have_value(str(n))
        expect(page.locator("#ln-max span").nth(2)).to_contain_text(
            "≥ " + copper[need] if need >= 0 else "—")
        page.locator("#ln-supply").fill("400")
    assert at(1, 1) < at(6, 4) < at(14, 8)
    # What the map spans follows the line.
    page.locator("#ln-feeder").fill("70")
    assert page.evaluate("document.querySelectorAll('#ln-map rect[data-ln-c^=\"160,\"]').length") == 16


@pytest.mark.device_args("--v2")
def test_the_line_of_the_v2_bars(page):
    """Their watts, their converter and the most one may draw."""
    nav(page, "line")
    page.locator("#ln-volts button", has_text="48 V").click()
    page.locator("#ln-kind").select_option("rgb120")
    page.locator("#ln-supply").fill("384")
    page.locator("#ln-count").fill("8")
    expect(page.locator("#ln-full")).to_have_value("43.2")
    expect(page.locator("#ln-say")).to_have_text("OK at 100 %")
    for text in ("376 W", "7.8 A", "2.7 %", "46.7 V", "45 W", "≤ 48 W"):
        expect(page.locator("#ln-load")).to_contain_text(text)
    expect(page.locator("#ln-max")).to_contain_text("≤ 8")
    page.locator("#ln-count").fill("10")
    expect(page.locator("#ln-say")).to_have_text(re.compile(r"OK up to (7|8)\d %"))
    expect(page.locator("#ln-why")).to_have_text("At 100 %: supply exceeded")
    page.locator("#ln-count").fill("1")  # everything on: one is too much for its connector
    page.locator("#ln-kind").select_option("rgbw120")
    expect(page.locator("#ln-why")).to_have_text("At 100 %: power per fixture exceeded")
    page.locator("#ln-full").fill("60")  # no longer the bar of the list, nor its limit
    expect(page.locator("#ln-kind")).to_have_value("own")
    expect(page.locator("#ln-say")).to_have_text("OK at 100 %")


def test_nothing_of_v2_without_its_shield(page, device):
    """RibBit, its search and its bars are not even named."""
    assert device.get("/api/config")["shield"] == 1
    nav(page, "line")
    page.locator("#ln-volts button", has_text="48 V").click()
    expect(page.locator("#ln-kind")).to_be_hidden()
    nav(page, "channels")
    options = page.locator("#cd-proto option").all_text_contents()
    assert len(options) == 8 and not any("RibBit" in o or "DMX" in o for o in options)
    expect(page.locator("#cd-row-line")).to_be_hidden()
    for method, path in (("GET", "/api/ribbit"), ("POST", "/api/ribbit/detect")):
        status = page.evaluate("(a) => fetch(a[1], {method: a[0], body: a[0] === 'POST' ? '{\"output\":0}' : undefined})"
                               ".then(r => r.status)", [method, path])
        assert status == 404


@pytest.mark.device_args("--v2")
def test_an_output_is_a_dmx512_port(page, device):
    """The copy of a universe: an address, and no part in the show."""
    nav(page, "channels")
    page.locator('[data-chan="1"]').first.click()
    page.locator("label:has(#cd-on)").click()
    expect(page.locator("#cd-dx-uni")).to_be_hidden()
    page.locator("#cd-proto").select_option("DMX512")
    for gone in ("#cd-fields", '[data-action="identify-chan"]'):
        expect(page.locator(gone)).to_be_hidden()
    page.locator("#cd-dx-uni").fill("7")
    page.locator("#cd-dx-first").fill("101")
    save(page)
    c = device.get("/api/config")["channels"][1]
    assert (c["protocol"], c["universe_start"], c["dmx_start"], c["universes"]) == (
        "DMX512", 7, 101, 1)
    expect(page.locator('#chan-list-mount [data-chan="1"]')).to_contain_text("ch 101–512 · U7")

    nav(page, "pixpatch")  # nothing to lay out
    page.locator('#pixpatch-list-mount [data-chan="1"]').click()
    expect(page.locator('[data-screen="pixpatch"] [data-dp-fields]')).to_be_hidden()
    expect(page.locator('[data-screen="pixpatch"] [data-dp-off]')).to_have_text(
        "DMX512 output: address in Outputs")

    # Back to LEDs: the fixtures it had, at the address it took.
    nav(page, "channels")
    page.locator('[data-chan="1"]').first.click()
    page.locator("#cd-proto").select_option("WS2815")
    expect(page.locator("#cd-fields")).to_be_visible()
    expect(page.locator("#cd-row-dmx")).to_be_hidden()
    expect(page.locator("[data-lay-row]")).not_to_have_count(0)
    save(page)
    assert device.get("/api/config")["channels"][1]["universe_start"] == 7


@pytest.mark.device_args("--v2")
def test_autodetect_sets_an_output_up(page, device):
    """One click: what the cards say becomes the fixtures, and the 48 V line."""
    page.on("dialog", lambda d: d.accept())
    nav(page, "channels")
    page.locator('[data-chan="1"]').first.click()
    expect(page.locator("#cd-row-line")).to_be_hidden()
    page.locator("label:has(#cd-on)").click()
    page.locator("#cd-proto").select_option("RibBit")
    expect(page.locator("#cd-row-line")).to_be_visible()
    expect(page.locator("#cd-row-clk")).to_be_hidden()
    expect(page.locator("#cd-row-gaps")).to_be_hidden()  # no bar yet
    expect(page.locator("[data-rb-say]")).to_contain_text("No card detected")
    page.locator("#cd-rate").select_option("8000000")
    page.locator("#rb-detect").click()  # saves the protocol, then asks

    expect(page.locator(".ft small")).to_have_count(18)  # nine cards
    expect(page.locator("[data-rb-say]")).to_have_text("Supplies 1 · Bars 8 · 840 LED")
    expect(page.locator("[data-rb-warn]")).to_have_text("Bars without LED count, not driven: 1")
    expect(page.locator("#cd-proto")).to_have_value("RibBit")  # white or not
    expect(page.locator("#cd-proto option").last).to_have_text("RibBit")
    expect(page.locator("#cd-row-order")).to_be_hidden()  # the bars know theirs
    c = device.get("/api/config")["channels"][1]
    assert c["protocol"] == "RibBit" and c["clock_hz"] == 8000000
    bare = fixtures(*([1 + 120 * k, 120] for k in range(7)))
    assert c["fixtures"] == [dict(f, white="substitute") for f in bare]
    line = device.get("/api/ribbit")["lines"][0]
    assert line["output"] == 1 and line["cards"][0] == {
        "model": "supply", "serial": "0000000201", "version": "1.0", "amps": 6.7}

    # A bar that lights is a fixture, with its settings; its size is its own.
    names = page.locator(".ft-r:has([data-ft-on]) > span[title]")
    expect(names).to_have_text([re.compile(f"^F{k}card {k + 1}$") for k in range(1, 8)])
    expect(page.locator("#ft-n")).to_have_text("7 of 7 selected")
    expect(page.locator("[data-lay-row], [data-lay-del], [data-lay-add]")).to_have_count(0)
    cell(page, "F3", "rev").select_option("1")
    expect(cell(page, "all", "rev")).to_have_value("")  # they differ
    save(page)
    assert device.get("/api/config")["channels"][1]["fixtures"] == [
        dict(f, white="substitute", reversed=k == 2) for k, f in enumerate(bare)]
    expect(cell(page, "F3", "rev")).to_have_value("1")

    # A strip has its list, and the bars are back with the line.
    page.locator("#cd-proto").select_option("WS2815")
    expect(page.locator("[data-lay-row]")).to_have_count(7)
    expect(cell(page, "all", "white")).to_have_count(0)
    save(page)
    page.locator("#cd-proto").select_option("RibBit")
    save(page)
    expect(page.locator("[data-lay-row]")).to_have_count(0)
    expect(cell(page, "F3", "rev")).to_have_value("1")

    # What a bar does with its white LED is kept by the bar: written in it on save.
    white = lambda: [k.get("white") for k in device.get("/api/ribbit")["lines"][0]["cards"]]
    assert white() == [None] + ["substitute"] * 8
    cell(page, "F2", "white").select_option("add")
    expect(cell(page, "all", "white")).to_have_value("")
    assert white() == [None] + ["substitute"] * 8  # not before
    save(page)
    assert white() == [None, "substitute", "add"] + ["substitute"] * 6
    expect(cell(page, "F2", "white")).to_have_value("add")
    nav(page, "line")  # filled in by the search, then: one bar may light its four LEDs
    expect(page.locator("#ln-kind")).to_have_value("rgbw120")
    nav(page, "channels")
    cell(page, "all", "white").select_option("off")
    cell(page, "all", "bri").fill("90")
    save(page)
    assert white() == [None] + ["off"] * 7 + ["substitute"]  # the last has no length: no fixture
    assert {f["brightness"] for f in device.get("/api/config")["channels"][1]["fixtures"]} == {90}

    nav(page, "line")
    expect(page.locator("#ln-count")).to_have_value("7")
    expect(page.locator("#ln-supply")).to_have_value("322")  # 6.7 A
    page.locator("#ln-count").fill("2")
    page.locator("[data-ln-from]").click()
    expect(page.locator("#ln-count")).to_have_value("7")
    expect(page.locator("#ln-kind")).to_have_value("rgb120")  # never the four, white off

    # Nobody there: said so, and the output stays as it was.
    nav(page, "channels")
    page.locator('[data-chan="7"]').first.click()
    page.locator("label:has(#cd-on)").click()
    page.locator("#cd-proto").select_option("RibBit")
    page.locator("#rb-detect").click()
    expect(page.locator("[data-rb-warn]")).to_contain_text("No card answers")
    assert device.get("/api/config")["channels"][7]["protocol"] == "RibBit"


def test_drag_an_effect_and_the_scenes_follow(page, device):
    nav(page, "effects")
    first = device.get("/api/config")["effects"][0]["name"]
    drag(page, page.locator('[data-fx-row="0"] [data-frow-grip]'),
         page.locator('[data-fx-row="3"]'))
    expect(page.locator('[data-fx-row="3"]')).to_contain_text(first)
    time.sleep(0.3)
    cfg = device.get("/api/config")
    assert cfg["effects"][3]["name"] == first
    assert cfg["scenes"][0]["parts"][0]["effect"] == 3  # scene 1 kept its look
    assert cfg["scenes"][1]["parts"][0]["effect"] == 0


def test_effect_colours_add_reorder_remove_middle(page, device):
    nav(page, "effects")
    page.locator('[data-fx-row="3"]').click()  # Blobs: 3 colours
    chips = page.locator('[data-cols="fx3"]')
    chip = lambda k: chips.locator(f'[data-col="{k}"]')
    before = device.get("/api/config")["effects"][3]["colors"]
    assert len(before) == 3
    drag(page, chip(0).locator("[data-col-grip]"), chip(2))
    chip(1).locator("[data-col-del]").click()  # the middle one
    chips.locator("[data-col-add]").click()
    save(page)
    after = device.get("/api/config")["effects"][3]["colors"]
    assert after[0] == before[1] and after[1] == before[0] and len(after) == 3


def test_generator_dropdown_and_param_slider(page, device):
    nav(page, "effects")
    page.locator("[data-fx-gen]").select_option(label="Fire")
    expect(page.locator("[data-fx-param]")).to_have_count(0)  # fire has no param
    page.locator("[data-fx-gen]").select_option(label="Twinkle")
    page.locator("[data-fx-param]").fill("120")
    page.locator("[data-fx-speed]").fill("200")
    save(page)
    e = device.get("/api/config")["effects"][0]
    assert e["generator"] == 6 and e["param"] == 120 and e["speed"] == 200


def test_dimmer_phaser_and_invert(page, device):
    nav(page, "effects")
    expect(page.locator("[data-fx-phrate]")).to_have_count(0)  # no phaser: no phaser sliders
    page.locator("[data-fx-wave]").select_option("sin")
    page.locator("[data-fx-phrate]").fill("20")
    expect(page.locator("[data-fx-phrateval]")).to_have_value("1.00 Hz · 60 BPM")
    page.locator("[data-fx-phspread]").fill("16")
    expect(page.locator("[data-fx-phspreadval]")).to_have_value("1 cycle")
    page.locator("[data-fx-phwidth]").fill("128")
    page.locator("[data-fx-phlow]").fill("51")
    expect(page.locator("[data-fx-phlowval]")).to_have_value("20 %")
    page.locator("[data-fx-phrev]").check(force=True)
    page.locator("[data-fx-invert]").check(force=True)
    save(page)
    e = device.get("/api/config")["effects"][0]
    assert e["phaser"] == {"wave": "sin", "rate": 20, "spread": 16, "width": 128, "low": 51,
                           "attack": 0, "decay": 0, "reverse": True}
    assert e["invert"] is True
    # Reloaded from the box, the card shows what was saved.
    expect(page.locator("[data-fx-wave]")).to_have_value("sin")
    expect(page.locator("[data-fx-phrate]")).to_have_value("20")
    expect(page.locator("[data-fx-invert]")).to_be_checked()

    # A PWM gets its attack and decay: the edges of the lit part.
    expect(page.locator("[data-fx-phattack]")).to_have_count(0)
    page.locator("[data-fx-wave]").select_option("pwm")
    expect(page.locator("[data-fx-phattackval]")).to_have_value("hard edge")
    page.locator("[data-fx-phattack]").fill("64")
    expect(page.locator("[data-fx-phattackval]")).to_have_value("25 %")
    page.locator("[data-fx-phdecay]").fill("128")
    save(page)
    ph = device.get("/api/config")["effects"][0]["phaser"]
    assert ph["wave"] == "pwm" and ph["attack"] == 64 and ph["decay"] == 128

    page.locator("[data-fx-wave]").select_option("none")
    page.locator("[data-fx-invert]").uncheck(force=True)
    save(page)
    e = device.get("/api/config")["effects"][0]
    assert e["phaser"]["wave"] == "none" and e["invert"] is False


def test_block_groups_wings(page, device):
    nav(page, "effects")
    expect(page.locator("[data-fx-mxblockval]")).to_have_value("off")
    page.locator("[data-fx-mxblock]").fill("3")
    expect(page.locator("[data-fx-mxblockval]")).to_have_value("3 px")
    page.locator("[data-fx-mxgroups]").fill("4")
    page.locator("[data-fx-mxwings]").fill("2")
    expect(page.locator("[data-fx-mxwingsval]")).to_have_value("2 parts")
    save(page)
    assert device.get("/api/config")["effects"][0]["matricks"] == {"block": 3, "groups": 4, "wings": 2}
    expect(page.locator("[data-fx-mxgroups]")).to_have_value("4")  # reloaded from the box
    page.locator("[data-fx-mxwings]").fill("1")  # one part is no wings at all
    expect(page.locator("[data-fx-mxwingsval]")).to_have_value("off")
    save(page)
    assert device.get("/api/config")["effects"][0]["matricks"]["wings"] == 0


def test_every_slider_takes_a_typed_value(page, device):
    nav(page, "effects")
    page.locator("[data-fx-wave]").select_option("pwm")

    def typed(kind, text, shown, steps):
        page.locator(f"[data-fx-{kind}val]").fill(text)
        page.locator(f"[data-fx-{kind}val]").press("Enter")
        expect(page.locator(f"[data-fx-{kind}val]")).to_have_value(shown)
        assert page.locator(f"[data-fx-{kind}]").input_value() == str(steps), (kind, text)

    # A number counts in the unit shown, or in another one by name.
    typed("phrate", "2", "2.00 Hz · 120 BPM", 40)
    typed("phrate", "90 bpm", "1.50 Hz · 90 BPM", 30)
    typed("phspread", "0,5", "0.5 cycles", 8)  # a comma is a decimal point too
    typed("phspread", "360°", "1 cycle", 16)
    typed("phspread", "10", "10 cycles", 160)  # past the end of the track (4 cycles)
    typed("phwidth", "75", "75 %", 191)
    typed("phlow", "20%", "20 %", 51)
    typed("phattack", "100", "100 %", 255)
    typed("phdecay", "hard edge", "hard edge", 0)  # the word for 0
    typed("mxblock", "40", "40 px", 40)
    typed("mxwings", "3", "3 parts", 3)
    typed("speed", "2.5 Hz", "2.6 Hz", 11)  # a solid colour's speed is its strobe rate
    typed("speed", "999", "60.0 Hz", 255)   # held to the most it takes
    typed("speed", "nonsense", "60.0 Hz", 255)  # not a value: what was there
    page.locator("[data-fx-gen]").select_option(label="Stripes")
    typed("speed", "30", "30", 30)
    typed("speed", "50 %", "128", 128)
    typed("param", "100", "100", 100)

    # The arrows step the value, Escape leaves it as it was.
    field = page.locator("[data-fx-paramval]")
    field.press("ArrowUp")
    expect(field).to_have_value("101")
    field.press("Shift+ArrowDown")
    expect(field).to_have_value("91")
    field.fill("7")
    field.press("Escape")
    expect(field).to_have_value("91")
    save(page)
    e = device.get("/api/config")["effects"][0]
    assert e["speed"] == 128 and e["param"] == 91
    assert e["phaser"] == {"wave": "pwm", "rate": 30, "spread": 160, "width": 191, "low": 51,
                           "attack": 255, "decay": 0, "reverse": False}
    assert e["matricks"] == {"block": 40, "groups": 0, "wings": 3}

    # The settings' sliders too.
    nav(page, "auto")
    page.locator("#a-fsdelay-val").fill("2 min")
    page.locator("#a-fsdelay-val").press("Tab")
    expect(page.locator("#a-fsdelay-val")).to_have_value("120 s")
    save(page)
    assert device.get("/api/config")["global"]["failsafe_timeout_s"] == 120
    # A timeout past the track stays what it is when the page saves again.
    expect(page.locator("#a-fsdelay")).to_have_value("120")


# ── channels ─────────────────────────────────────────────────────────────────

def test_leds_above_the_budget_warn_and_are_kept(page, device):
    nav(page, "channels")
    expect(page.locator("#cd-pixwarn")).to_be_hidden()
    page.locator("#cd-lay-n-0").fill("1024")
    expect(page.locator("#cd-pix")).to_contain_text("1 fixture · 1024 LED (max 512 @ 60 Hz)")
    expect(page.locator("#cd-pixwarn")).to_be_visible()
    save(page)
    ch = device.get("/api/config")["channels"][0]
    assert ch["leds"] == 1024 and ch["max_pixels"] == 512


def test_dead_pixel_gaps_editor(page, device):
    nav(page, "channels")
    page.locator('[data-lay-add="d"]').click()  # after its fixture
    page.locator("#cd-lay-n-1").fill("2")
    save(page)
    ch = device.get("/api/config")["channels"][0]
    assert ch["gaps"] == [[ch["pixel_count"] + 1, 2]]


def test_an_output_is_its_fixtures_one_at_least(page, device):
    device.post("/api/channel/0", {"protocol": "WS2815", "fixtures": fixtures([1, 60]), "gaps": []})
    page.reload()
    nav(page, "channels")
    expect(page.locator("[data-lay-row]")).to_have_count(1)
    expect(page.locator("#cd-pix")).to_contain_text("1 fixture · 60 LED")
    page.locator("#cd-gaps [data-k=bri]").last.fill("80")
    page.locator("#cd-gaps [data-k=rev]").last.select_option("1")
    page.locator('[data-lay-add="f"]').click()  # the next one: as long as the last, set as it is
    expect(page.locator("#cd-lay-n-1")).to_have_value("60")
    expect(page.locator("#cd-pix")).to_contain_text("2 fixtures · 120 LED")
    save(page)
    ch = device.get("/api/config")["channels"][0]
    assert ch["fixtures"] == [dict(f, brightness=80) for f in fixtures([1, 60, 1], [61, 60, 1])]
    assert ch["gaps"] == [] and ch["pixel_count"] == 120
    # The last fixture does not go away.
    page.locator('[data-lay-del="0"]').click()
    expect(page.locator("[data-lay-row]")).to_have_count(1)
    page.locator('[data-lay-del="0"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("one fixture at least")
    expect(page.locator("[data-lay-row]")).to_have_count(1)
    save(page)
    assert len(device.get("/api/config")["channels"][0]["fixtures"]) == 1


def test_the_fixtures_are_set_one_by_one_or_together(page, device):
    device.post("/api/channel/0", {"protocol": "SK6812", "color_order": "GRBW", "gaps": [],
                                   "fixtures": fixtures(*([1 + 30 * k, 30] for k in range(6)))})
    page.reload()
    nav(page, "channels")
    got = lambda key: [f[key] for f in device.get("/api/config")["channels"][0]["fixtures"]]
    count = page.locator("#ft-n")
    expect(count).to_have_text("6 of 6 selected")  # all of them, to begin with
    cell(page, "all", "bri").fill("200")
    expect(cell(page, "F4", "bri")).to_have_value("200")
    page.locator('[data-ft-sel="odd"]').click()
    expect(count).to_have_text("3 of 6 selected")
    cell(page, "all", "rev").select_option("1")
    cell(page, "all", "wb").fill("#ff8000")
    page.locator('[data-ft-sel="odd"]').click()  # the other half
    cell(page, "all", "white").select_option("add")
    cell(page, "all", "grp").fill("99")
    cell(page, "all", "grp").blur()
    expect(cell(page, "F2", "grp")).to_have_value("8")  # the most there is
    expect(cell(page, "F1", "grp")).to_have_value("1")
    cell(page, "all", "grp").fill("3")
    cell(page, "F2", "grp").fill("")  # no number: as it was
    cell(page, "F2", "grp").blur()
    expect(cell(page, "F2", "grp")).to_have_value("3")
    expect(page.locator("#cd-pix")).to_contain_text("6 fixtures · 180 LED")
    expect(page.locator("#cd-pix")).to_contain_text("· 120 px")
    save(page)
    assert got("brightness") == [200] * 6
    assert got("reversed") == [True, False] * 3
    assert got("wb") == ["#ff8000", "#ffffff"] * 3
    assert got("white") == ["substitute", "add"] * 3
    assert got("grouping") == [1, 3] * 3
    assert device.get("/api/config")["channels"][0]["pixel_count"] == 120
    expect(count).to_have_text("3 of 6 selected")  # as it was before the save

    # Values that differ are said so, and stay while another field is changed.
    page.locator('[data-ft-sel="all"]').click()
    expect(cell(page, "all", "rev")).to_have_value("")
    expect(cell(page, "all", "grp")).to_have_attribute("placeholder", "≠")
    expect(cell(page, "all", "bri")).to_have_value("200")
    cell(page, "all", "bri").fill("60")
    # One alone, by its own row, or ticked by itself.
    cell(page, "F5", "bri").fill("10")
    page.locator('[data-ft-sel="none"]').click()
    expect(cell(page, "all", "bri")).to_be_disabled()
    page.locator('[data-ft-on="1"]').check()
    expect(count).to_have_text("1 of 6 selected")
    cell(page, "all", "rev").select_option("1")
    save(page)
    assert got("brightness") == [60, 60, 60, 60, 10, 60]
    assert got("reversed") == [True, True, True, False, True, False]
    assert got("grouping") == [1, 3] * 3


def test_leds_of_no_fixture_left_between_two_are_shown_and_go(page, device):
    device.post("/api/channel/0", {"protocol": "WS2815", "fixtures": fixtures([1, 20], [31, 20]), "gaps": []})
    page.reload()
    nav(page, "channels")
    expect(page.locator("[data-lay-row='1']")).to_contain_text("LEDs without fixture")
    expect(page.locator("#cd-pix")).to_contain_text("2 fixtures · 40 LED")
    page.locator('[data-lay-del="2"]').click()  # what followed belongs to nothing any more
    expect(page.locator("[data-lay-row]")).to_have_count(1)
    save(page)
    ch = device.get("/api/config")["channels"][0]
    assert ch["fixtures"] == fixtures([1, 20]) and ch["pixel_count"] == 20


def test_fixtures_by_size_in_order_and_reordered_by_drag(page, device):
    nav(page, "channels")
    # 5 bars of 59 LEDs, one dead LED between two bars.
    page.locator("#lay-rep-n").fill("5")
    page.locator("#lay-rep-l").fill("59")
    page.locator("#lay-rep-k").fill("1")
    page.locator("[data-lay-fill]").click()
    expect(page.locator("#cd-pix")).to_contain_text("5 fixtures · 295 LED")
    expect(page.locator("#cd-lay-viz")).to_contain_text("F5")
    save(page)
    ch = device.get("/api/config")["channels"][0]
    assert ch["fixtures"] == fixtures([1, 59], [61, 59], [121, 59], [181, 59], [241, 59])
    assert ch["gaps"] == [[60, 1], [120, 1], [180, 1], [240, 1]]
    assert ch["pixel_count"] == 295
    # Sizes only: the first bar grows, every later one moves along.
    page.locator("#cd-lay-n-0").fill("70")
    page.locator("#cd-lay-n-0").dispatch_event("change")
    expect(page.locator("#cd-pix")).to_contain_text("306 LED")
    # Drag the last bar to the top: positions follow the order.
    page.locator("#cd-lay-n-8").fill("20")
    page.locator("#cd-lay-n-8").dispatch_event("change")
    drag(page, page.locator("[data-lay-row='8'] [data-lay-grip]"), page.locator("[data-lay-row='0']"))
    save(page)
    ch = device.get("/api/config")["channels"][0]
    assert ch["fixtures"][:2] == fixtures([1, 20], [21, 70])
    # Its settings go along, and the pattern keeps those of each rank.
    cell(page, "F2", "rev").select_option("1")
    expect(page.locator("#cd-lay-viz")).to_contain_text("⇄")
    drag(page, page.locator("[data-lay-row='1'] [data-lay-grip]"), page.locator("[data-lay-row='0']"))
    expect(cell(page, "F1", "rev")).to_have_value("1")
    page.locator("#lay-rep-n").fill("3")
    page.locator("#lay-rep-l").fill("10")
    page.locator("#lay-rep-k").fill("0")
    page.locator("[data-lay-fill]").click()
    save(page)
    assert device.get("/api/config")["channels"][0]["fixtures"] == fixtures([1, 10, 1], [11, 10], [21, 10])


def test_fixture_groups_pick_order_and_save(page, device):
    device.post("/api/channel/0", {"protocol": "WS2815", "fixtures": fixtures([1, 59], [61, 59], [121, 59], [181, 59], [241, 59]), "gaps": [[60, 1], [120, 1], [180, 1], [240, 1]]})
    page.reload()
    nav(page, "groups")
    page.locator("[data-grp-new]").click()
    page.locator("#grp-name").fill("Top")
    page.locator("#grp-name").dispatch_event("change")
    page.locator('[data-gm-add="0,2"]').click()
    page.locator('[data-gm-all="0"]').click()  # the rest of output 1, after it
    expect(page.locator("[data-gm-row]")).to_have_count(5)
    page.locator('[data-gm-add="0,4"]').click()  # picked again: removed
    page.locator('[data-grp-order="rev"]').click()
    save(page)
    g = device.get("/api/config")["groups"]
    assert g == [{"name": "Top", "members": [[0, 3], [0, 1], [0, 0], [0, 2]]}]
    drag(page, page.locator("[data-gm-row='3'] [data-gm-grip]"), page.locator("[data-gm-row='0']"))
    save(page)
    assert device.get("/api/config")["groups"][0]["members"][0] == [0, 2]


def test_the_order_of_a_group(page, device):
    small_stage(device)
    device.post("/api/groups", {"groups": [{"name": "Bars", "members": [[0, 2], [0, 0], [0, 3], [0, 1]]}]})
    page.reload()
    nav(page, "groups")
    bars = lambda: [m[1] for m in device.get("/api/config")["groups"][0]["members"]]

    def order(how, want):
        page.locator(f'[data-grp-order="{how}"]').click()
        save(page)
        assert bars() == want, how
    order("lr", [0, 1, 2, 3])  # by where they hang on the stage plan
    order("rl", [3, 2, 1, 0])
    order("rev", [0, 1, 2, 3])
    page.locator('[data-grp-order="alt"]').click()
    save(page)
    assert bars() == [0, 2, 1, 3]
    page.locator('[data-grp-order="mid"]').click()
    save(page)
    assert sorted(bars()[:2]) == [1, 2] and sorted(bars()[2:]) == [0, 3]
    # By hand: the hand slides over them on the plan, from the right.
    page.locator("[data-grp-num]").click()
    expect(page.locator("[data-grp-num]")).to_contain_text("Next: 1")
    box = page.locator("#grp-stage").bounding_box()
    y = box["y"] + box["height"] / 2
    page.mouse.move(box["x"] + box["width"] - 3, y)
    page.mouse.down()
    page.mouse.move(box["x"] + 3, y, steps=60)
    page.mouse.up()
    page.locator("[data-grp-num]").click()
    save(page)
    members = device.get("/api/config")["groups"][0]["members"]
    assert [f for o, f in members if o == 0] == [3, 2, 1, 0]


def test_one_group_per_output(page, device):
    small_stage(device)
    device.post("/api/groups", {"groups": []})
    page.reload()
    nav(page, "groups")
    page.locator("[data-grp-outs]").click()
    save(page)
    groups = device.get("/api/config")["groups"]
    assert [g["members"] for g in groups] == [[[0, k] for k in range(4)], [[1, 0]], [[2, 0]]]


def test_a_scene_takes_over_only_its_own_groups(page, device):
    device.post("/api/groups", {"groups": [{"name": "Top", "members": [[0, 0]]}, {"name": "Centre", "members": [[1, 0]]}]})
    device.post("/api/scene/1", {"parts": [{"group": 1, "effect": 1}]})
    page.reload()
    nav(page, "scenes")
    page.locator('[data-scene-row="0"]').click()
    page.locator('[data-sc-playon="1"]').click()
    playing(device, {-1: 0})
    page.locator('[data-scene-row="1"]').click()
    page.locator('[data-pt-rev="0"]').check()  # saved first, then played
    page.locator('[data-sc-playon="2"]').click()
    playing(device, {-1: 0, 1: 1})
    assert device.get("/api/config")["scenes"][1]["parts"][0]["reverse"] is True
    expect(page.locator('[data-sc-playing="2"]')).to_contain_text("Centre")
    expect(page.locator('[data-sc-outs="1"]')).to_contain_text("Centre")
    expect(page.locator('[data-sc-outs="0"]')).to_contain_text("Everything")
    page.locator('[data-sc-stop="2"]').click()  # stops that one only
    playing(device, {-1: 0})
    page.locator('[data-scene-row="0"] [data-sc-play]').click()  # playing: stops it
    playing(device, {})
    expect(page.locator('[data-sc-outs="0"]')).to_have_count(0)


# ── DMX profiles ─────────────────────────────────────────────────────────────

def test_dmx_profiles_editor(page, device):
    nav(page, "profiles")
    rows = page.locator("[data-pf-row]")
    expect(rows).to_have_count(4)  # the presets
    expect(rows.nth(2)).to_contain_text("RGB FX")
    expect(rows.nth(2)).to_contain_text("6 ch")

    page.locator("[data-pf-new]").click()
    expect(rows).to_have_count(5)
    page.locator("#pf-name").fill("Bars")
    page.locator('[data-pf-preset="dim_rgb"]').click()  # a preset keeps a name of one's own
    expect(page.locator("#pf-name")).to_have_value("Bars")
    expect(page.locator("[data-pf-slot]")).to_have_count(4)
    page.locator('[data-pf-fine="0"]').check()  # a 16-bit dimmer takes two channels
    expect(page.locator("#pf-foot")).to_have_text("5 ch")
    page.locator("[data-pf-add]").click()
    page.locator('[data-pf-fn="4"]').select_option("bank")
    page.locator('[data-pf-fn="3"]').select_option("red")
    page.locator('[data-pf-idx="3"]').select_option("1")  # the second colour's red
    page.locator('[data-pf-up="4"]').click()  # the effect channel before it
    page.locator('[data-pf-del="1"]').click()  # the first red goes
    expect(page.locator("[data-pf-ofl]")).to_have_css("pointer-events", "none")  # unsaved
    save(page)
    p = device.get("/api/config")["profiles"][4]
    assert p["name"] == "Bars" and p["footprint"] == 5
    assert [(s["fn"], s["index"], s["fine"]) for s in p["slots"]] == [
        ("dimmer", 0, True), ("green", 0, False), ("bank", 0, False), ("red", 1, False)]
    # Saved: the fixture profile downloads, named after the profile.
    with page.expect_download() as dl:
        page.locator("[data-pf-ofl]").click()
    ofl = json.loads(open(dl.value.path()).read())
    assert ofl["name"] == "pixfrog Bars" and ofl["modes"][0]["name"] == "5-channel"

    page.locator("[data-pf-remove]").click()
    save(page)
    assert len(device.get("/api/config")["profiles"]) == 4


def test_a_network_change_is_applied_at_once_and_the_page_follows(page, device):
    nav(page, "network")
    page.locator('[data-dhcp="0"]').click()
    page.locator("#n-ip").fill("10.1.2.3")
    page.locator("#n-mask").fill("255.255.255.0")
    page.locator("#n-gw").fill("10.1.2.1")
    save(page)
    # The box re-addressed itself: the page says where and waits for it.
    expect(page.locator("#pf-netmove")).to_be_visible()
    expect(page.locator("#pf-netmove")).to_contain_text("http://10.1.2.3/")
    expect(page.locator("[data-netmove-link]")).to_have_attribute("href", "http://10.1.2.3/")
    page.locator("[data-netmove-stay]").click()
    expect(page.locator("#pf-netmove")).to_have_count(0)
    g = device.get("/api/config")["global"]
    assert g["ip"] == "10.1.2.3" and not g["dhcp"]
    # Back on DHCP: nowhere known to go, the screen will tell.
    page.locator('[data-dhcp="1"]').click()
    save(page)
    expect(page.locator("#pf-netmove")).to_contain_text("DHCP")
    page.locator("[data-netmove-stay]").click()
    # Something else in the same group does not re-address the box.
    page.locator("#n-long").fill("the box")
    save(page)
    expect(page.locator("#pf-netmove")).to_have_count(0)
    expect(page.locator("footer")).to_contain_text("applied at once")


def test_osc_and_who_wins_first_are_set_on_the_network_screen(page, device):
    nav(page, "network")
    expect(page.locator("#a-osc")).not_to_be_checked()
    expect(page.locator("#a-oscport")).to_have_value("8000")
    expect(page.locator("#a-prio")).to_have_value("dmx,osc,pixels")
    page.locator("label", has=page.locator("#a-osc")).click()
    page.locator("#a-oscport").fill("9000")
    page.locator("#a-prio").select_option("pixels,osc,dmx")
    save(page)
    g = device.get("/api/config")["global"]
    assert (g["osc_enabled"], g["osc_port"], g["priority"]) == (True, 9000, "pixels,osc,dmx")
    assert device.get("/api/status")["osc_running"]
    expect(page.locator('[data-live="osc-state"]')).to_have_text("0 messages, 0 refused")
    page.reload()
    nav(page, "network")
    expect(page.locator("#a-osc")).to_be_checked()
    expect(page.locator("#a-prio")).to_have_value("pixels,osc,dmx")


@pytest.mark.device_args("--demo")
def test_live_shows_colours_changed_one_by_one_and_what_waits(page, device):
    nav(page, "live")
    act(page, "scene:1").click()
    playing(device, {-1: 1})
    device.post("/api/show", {"set": {"slots": ["#123456"]}})
    chip = page.locator('[data-lv-hand="all"]')
    until(lambda: "18, 52, 86" in chip.evaluate("e => e.style.background"), "the first colour is the one set")
    expect(act(page, "palette:own")).not_to_have_class(LIT)
    act(page, "clear").click()
    asked(device, {})
    # Pixels before looks: the page says where one waits — all but outputs 5
    # and 6 of the demo receive some.
    expect(page.locator("#lv-under")).to_be_hidden()
    device.post("/api/global", {"priority": "pixels,dmx,osc"})
    showing(device, covered=0b1001111)
    expect(page.locator("#lv-under")).to_have_text(re.compile(r"^Outputs 1, 2, 3, 4, 7: pixels have priority"))
    device.post("/api/global", {"priority": "dmx,osc,pixels"})
    expect(page.locator("#lv-under")).to_be_hidden()


def test_an_output_is_switched_on_and_off_not_given_an_off_protocol(page, device):
    device.post("/api/channel/1", {"protocol": "SK6812", "fixtures": fixtures([1, 30])})
    page.reload()
    nav(page, "channels")
    expect(page.locator("#cd-proto option[value='Off']")).to_have_count(0)  # on / off is the switch
    expect(page.locator("#cd-proto option[value='WS2811']")).to_have_count(1)  # every protocol the box has
    page.locator('#chan-list-mount [data-chan="1"]').click()
    expect(page.locator("#cd-on")).to_be_checked()
    expect(page.locator("#cd-proto")).to_have_value("SK6812")
    page.locator("#cd-on").uncheck(force=True)
    expect(page.locator("#cd-row-proto")).to_be_hidden()
    expect(page.locator("#cd-fields")).to_be_hidden()
    expect(page.locator("#cd-offnote")).to_be_visible()
    save(page)
    assert device.get("/api/config")["channels"][1]["protocol"] == "Off"
    page.reload()
    nav(page, "channels")
    page.locator('#chan-list-mount [data-chan="1"]').click()
    expect(page.locator("#cd-on")).not_to_be_checked()
    page.locator("#cd-on").check(force=True)  # back on: the first protocol of the list, not the old one
    expect(page.locator("#cd-proto")).to_have_value("WS2815")
    expect(page.locator("#cd-pix")).to_contain_text("30 LED")
    save(page)
    c = device.get("/api/config")["channels"][1]
    assert c["protocol"] == "WS2815" and c["pixel_count"] == 30


def test_the_two_switches_of_an_output_pixels_and_fixtures(page, device):
    device.post("/api/channel/0", {"protocol": "WS2815", "universe_start": 1,
                                   "dmx_start": 1, "fixtures": fixtures([1, 20], [21, 20], [41, 20])})
    device.post("/api/channel/0", {"fix_universe": 1})  # an address inside the output's pixels
    page.reload()
    nav(page, "pixpatch")
    expect(page.locator("#cd-pixmap")).to_be_checked()  # pixel mapping alone: the default
    nav(page, "fixpatch")
    expect(page.locator("#cd-fixctl")).not_to_be_checked()
    expect(page.locator("#cd-fdmx")).to_be_hidden()  # each switch opens its own parameters
    expect(page.locator("[data-lay-prof]")).to_have_count(0)
    expect(page.locator('[data-screen="fixpatch"] [data-dp-note]')).to_be_hidden()

    # Both: the pixels keep their range, the fixtures get one of their own —
    # past the pixels, where the address they had would have sat on them.
    page.locator("#cd-fixctl").check()
    expect(page.locator("#cd-fdmx")).to_be_visible()
    expect(page.locator("#cd-funi-flat")).to_have_text("2")
    expect(page.locator('[data-screen="fixpatch"] [data-dp-note]')).to_contain_text("Effect channel at 0")
    profs = page.locator("[data-lay-prof]")
    expect(profs).to_have_count(3)
    addr = page.locator("[data-lay-addr]")
    expect(addr.nth(0)).to_have_text("U2 · 1")
    expect(addr.nth(1)).to_have_text("U2 · 4")  # RGB: 3 channels each
    profs.nth(0).select_option("2")  # RGB FX: 6 channels — the next fixtures move on
    expect(page.locator("[data-lay-addr]").nth(1)).to_have_text("U2 · 7")
    page.locator("[data-lay-prof]").nth(2).select_option("3")  # Full: 16 channels
    expect(page.locator("[data-ctl-note]")).to_contain_text("3 fixtures · 25 ch · U2 · 1 → U2 · 25")
    page.locator("#cd-fdmx").fill("500")  # the Full fixture would straddle: it opens universe 3
    expect(page.locator("[data-lay-addr]").nth(2)).to_have_text("U3 · 1")
    expect(page.locator("[data-dp-summary]").first).to_contain_text("3 universes")
    save(page)
    c = device.get("/api/config")["channels"][0]
    assert c["pixel_map"] and c["fixture_ctl"] and c["packing"] == "continuous"
    assert (c["universe_start"], c["dmx_start"]) == (1, 1)
    assert (c["fix_universe"], c["fix_dmx_start"]) == (2, 500)
    assert c["universes"] == 3  # one of pixels, two of fixtures
    assert c["fixtures"] == fixtures([1, 20, 0, 2], [21, 20], [41, 20, 0, 3])
    # The box computes the same addresses as the page.
    assert c["patch"] == [[2, 500, 6, 2], [2, 506, 3, 0], [3, 1, 16, 3]]
    expect(page.locator("#fixpatch-list-mount")).to_contain_text("U1 + FX U2")
    nav(page, "patch")
    expect(page.locator("#patch-mount")).to_contain_text("pixels")
    expect(page.locator("#patch-mount")).to_contain_text("U2–U3")
    expect(page.locator("#patch-mount")).to_contain_text("3 fixtures")

    # Fixtures alone: no pixel data, and no pixel parameters.
    nav(page, "pixpatch")
    page.locator("#cd-pixmap").uncheck()
    expect(page.locator("#cd-pack")).to_be_hidden()
    expect(page.locator("#cd-dmx")).to_be_hidden()
    expect(page.locator('[data-screen="pixpatch"] [data-dp-note]')).to_be_hidden()
    save(page)
    c = device.get("/api/config")["channels"][0]
    assert not c["pixel_map"] and c["fixture_ctl"] and c["universes"] == 2
    expect(page.locator("#pixpatch-list-mount")).to_contain_text("FX U2")

    # Neither: the output listens to no universe — both screens say so.
    nav(page, "fixpatch")
    expect(page.locator("[data-lay-prof]")).to_have_count(3)
    page.locator("#cd-fixctl").uncheck()
    expect(page.locator('[data-screen="fixpatch"] [data-dp-note]')).to_contain_text("scenes only")
    nav(page, "pixpatch")
    page.locator("[data-modal-confirm]").click()  # leaving with the change pending: save it
    expect(page.locator('[data-screen="pixpatch"] [data-dp-note]')).to_contain_text("scenes only")
    expect(page.locator("[data-lay-prof]")).to_have_count(0)
    expect(page.locator("[data-dp-summary]").first).to_contain_text("scenes only")
    save(page)
    c = device.get("/api/config")["channels"][0]
    assert not c["pixel_map"] and not c["fixture_ctl"] and c["universes"] == 0
    assert "patch" not in c
    nav(page, "patch")
    expect(page.locator("#patch-mount")).to_contain_text("scenes only")

    # Pixel mapping again: the output goes back to the layout and the address it had.
    nav(page, "pixpatch")
    page.locator("#cd-pixmap").check()
    expect(page.locator("#cd-pack")).to_have_value("continuous")
    expect(page.locator("#cd-uni-flat")).to_have_text("1")
    save(page)
    c = device.get("/api/config")["channels"][0]
    assert c["pixel_map"] and c["packing"] == "continuous" and c["universes"] == 1


def test_auto_patch_lays_the_fixtures_block_before_the_pixels_or_at_its_own_base(page, device):
    device.post("/api/channel/0", {"protocol": "WS2815", "fixtures": fixtures([1, 60]), "fixture_ctl": True})
    device.post("/api/channel/1", {"protocol": "WS2815", "fixtures": fixtures([1, 50]), "pixel_map": False,
                                   "fixture_ctl": True})
    page.reload()
    nav(page, "patch")
    expect(page.locator("#ap-fixbase")).to_be_hidden()
    page.locator('[data-action="autopatch"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("universes")
    chans = device.get("/api/config")["channels"]
    assert chans[0]["fix_universe"] == 0 and chans[1]["fix_universe"] == 1  # the fixtures first, a universe each
    assert chans[0]["universe_start"] == 2  # then the pixels
    page.locator("#ap-fix").select_option("base")
    expect(page.locator("#ap-fixbase")).to_be_visible()
    page.locator("#ap-fixbase").fill("40")
    page.locator('[data-action="autopatch"]').click()
    expect(page.locator("#patch-mount")).to_contain_text("U40")
    chans = device.get("/api/config")["channels"]
    assert [c["fix_universe"] for c in chans[:2]] == [40, 41]
    assert chans[0]["universe_start"] == 0  # the pixels from the base, the fixtures elsewhere
    expect(page.locator("#patch-mount")).to_contain_text("U41")


def test_a_fixture_keeps_its_profile_through_the_layout_editor(page, device):
    device.post("/api/channel/0", {"protocol": "WS2815",
                                   "fixtures": fixtures([1, 10, 0, 2], [11, 10, 1, 3], [21, 10])})
    page.reload()
    nav(page, "channels")
    page.locator("#cd-gam").fill("18")  # an edit of the channel that is not its layout
    save(page)
    c = device.get("/api/config")["channels"][0]
    assert c["gamma_x10"] == 18
    assert c["fixtures"] == fixtures([1, 10, 0, 2], [11, 10, 1, 3], [21, 10])


# ── system / global ──────────────────────────────────────────────────────────

def test_speaker_volume_and_test_button(page, device):
    nav(page, "system")
    expect(page.locator("#spk-card")).to_be_visible()  # the host box reports a speaker
    expect(page.locator("#spk-vol-val")).to_have_value("Off")  # off by default
    expect(page.locator('[data-action="audio-test"]')).to_be_disabled()
    page.locator("#spk-vol").fill("60")
    page.locator("#spk-vol").dispatch_event("change")
    expect(page.locator("#spk-vol-val")).to_have_value("60%")
    expect(page.locator('[data-action="audio-test"]')).to_be_enabled()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("saved")
    assert device.get("/api/config")["global"]["speaker_volume"] == 60


def test_refresh_rate_input(page, device):
    nav(page, "channels")  # with the outputs: it bounds their LED counts
    page.locator("#s-refresh").fill("45")
    save(page)
    assert device.get("/api/config")["global"]["refresh_hz"] == 45


def test_french_translation(page):
    nav(page, "system")
    page.locator("#s-lang").select_option("fr")
    nav(page, "dashboard")
    page.locator("[data-modal-confirm]").click()  # the language is a pending change: save it
    expect(page.locator("[data-screen-title]")).to_have_text("Tableau de bord")
    page.reload()
    expect(page.locator('[data-live="save-state"]')).to_have_text("✓ enregistré")


@pytest.mark.device_args("--password", "s3cret")
def test_password_prompt_on_write(page, device):
    page.on("dialog", lambda d: d.accept("s3cret"))
    nav(page, "channels")
    page.locator("#s-refresh").fill("50")
    save(page)
    assert device.get("/api/config")["global"]["refresh_hz"] == 50


# ── rollback banner ──────────────────────────────────────────────────────────

@pytest.mark.device_args("--rollback")
def test_rollback_banner_until_acknowledged(page, device):
    banner = page.locator("#rb-banner")
    expect(banner).to_be_visible()
    expect(banner).to_contain_text("v9.9.9-bad")
    page.locator('[data-action="rollback-ack"]').click()
    expect(banner).to_be_hidden()
    assert "rollback" not in device.get("/api/status")


# ── show control / DMX control ───────────────────────────────────────────────

def showing(device, **want):
    """Waits for the status to say so — a value, or a test of one — and returns it."""
    def there():
        sh = device.get("/api/status")["show"]
        return sh if all(v(sh[k]) if callable(v) else sh[k] == v for k, v in want.items()) else None
    until(there, lambda: f"the box shows {want}: {device.get('/api/status')['show']}")
    return there()


def playing(device, want, layer=0):
    """Waits for what plays on a layer: {group: scene}, -1 = everything; the
    scene -2 is a look of the hand's alone."""
    got = lambda rows: {r["group"]: r["scene"] for r in rows if r["layer"] == layer and r["scene"] != -1}
    return showing(device, rows=lambda rows: got(rows) == want)


def asked(device, want, group=-1, layer=0):
    """Waits for what the hand asks of a place: the "set" of its row, {} = nothing."""
    def there(rows):
        s = next((r["set"] for r in rows if (r["layer"], r["group"]) == (layer, group)), {})
        return want(s) if callable(want) else s == want
    return showing(device, rows=there)


def act(page, name):
    """What does this on the Live screen: "scene:1", "dark@g0", "beat"…"""
    return page.locator(f'#lv [data-lv-act="{name}"]')


def lv(page, key):
    """A slider of the Live screen, and its typed value."""
    row = page.locator(f'.sl:has([data-lv="{key}"])')
    return row, row.locator(".val-in")


def full(page):
    """The Live screen with all of its blocks."""
    nav(page, "live")
    page.locator('[data-lv-page="full"]').click()
    expect(page.locator("#lv-grid .lv-b")).to_have_count(10)


def type_in(field, text):
    field.fill(text)
    field.press("Enter")


LIT, NEAR = re.compile(r"\bon\b"), re.compile(r"\bnear\b")


@pytest.mark.device_args("--demo")
def test_live_plays_scenes_colours_and_effects_by_row(page, device):
    nav(page, "live")
    device.post("/api/show", {"scene": None})
    scenes = device.get("/api/config")["scenes"]
    expect(page.locator('#lv .pad[data-lv-act^="scene:"]')).to_have_count(len(scenes))

    # A pad plays a scene on everything, and lets go of it.
    act(page, "scene:1").click()
    playing(device, {-1: 1})
    expect(act(page, "scene:1")).to_have_class(LIT)
    expect(act(page, "scene:1")).to_contain_text("Everything")

    # Colours in columns, the groups in rows: a cell is for its row, and one
    # again lets go.
    act(page, "palette:5@g0").click()
    asked(device, {"palette": 5}, group=0)
    expect(act(page, "palette:5@g0")).to_have_class(LIT)
    expect(act(page, "palette:5@all")).not_to_have_class(LIT)
    act(page, "palette:2@all").click()
    asked(device, {"palette": 2})
    expect(act(page, "palette:2@g1")).to_have_class(NEAR)  # it follows everything
    expect(act(page, "palette:own@g1")).to_have_class(LIT)
    expect(act(page, "palette:2@g0")).not_to_have_class(NEAR)
    act(page, "palette:5@g0").click()
    asked(device, {}, group=0)
    expect(act(page, "palette:2@g0")).to_have_class(NEAR)

    # The pads on top are for the row that is picked.
    act(page, "pick@g0").first.click()
    expect(act(page, "pick@g0").first).to_have_class(LIT)
    act(page, "effect:4").click()
    asked(device, {"effect": 4}, group=0)
    expect(act(page, "effect:4")).to_have_class(LIT)
    expect(act(page, "effect:4@g0")).to_have_class(LIT)
    act(page, "pick@g0").first.click()  # again: everything
    expect(act(page, "pick@all").first).to_have_class(LIT)

    # A scene has its places: what the hand did over the last one goes with it.
    act(page, "scene:2").click()
    playing(device, {-1: 2})
    asked(device, {}, group=0)
    device.post("/api/show", {"groups": [0], "scene": 1})
    expect(act(page, "scene:1")).to_contain_text("Bars")
    act(page, "effect:4@g0").click()
    asked(device, {"effect": 4}, group=0)
    act(page, "clear").click()
    asked(device, {}, group=0)
    playing(device, {-1: 2, 0: 1})
    act(page, "stop").click()
    showing(device, rows=[])
    expect(act(page, "stop")).to_have_class(re.compile(r"\boff\b"))


@pytest.mark.device_args("--demo")
def test_live_shapes_and_spreads_a_look(page, device):
    full(page)
    device.post("/api/show", {"scene": None})
    act(page, "effect:4@g0").click()
    page.locator('[data-b="spread"] [data-lv-row]').select_option("g0")
    expect(act(page, "mode:chain")).to_have_class(NEAR)  # along the group, to begin with
    act(page, "wave:sin").click()  # it had no phaser: one that runs, one wave along
    act(page, "mode:mirror").click()
    act(page, "reverse").click()
    asked(device, {"effect": 4, "wave": "sin", "rate": 20, "spread": 16, "mode": "mirror", "reverse": True}, group=0)
    act(page, "mode:step").click()
    asked(device, lambda s: s["mode"] == "step", group=0)
    act(page, "effect:-1").click()  # steady: what tuned the last one goes with it
    asked(device, {"effect": -1, "mode": "step", "reverse": True}, group=0)
    # A row without anything to shape.
    page.locator('[data-b="shape"] [data-lv-row]').select_option("all")
    expect(page.locator("#lv-shape-of")).to_have_text("Nothing plays there")


def test_live_without_a_group_has_no_rows(page, device):
    nav(page, "live")
    expect(page.locator('#lv [data-lv-act^="pick@"]')).to_have_count(1)  # the master's name
    expect(page.locator("#lv .lv-mx, #lv [data-lv-row]")).to_have_count(0)
    expect(page.locator('#lv [data-lv^="level@"]')).to_have_count(1)
    act(page, "palette:3").click()
    asked(device, {"palette": 3})
    device.post("/api/groups", {"groups": [{"name": "Top", "members": [[0, 0]]}]})
    page.reload()
    nav(page, "live")
    expect(act(page, "palette:3@g0")).to_have_class(NEAR)
    expect(page.locator('#lv [data-lv^="level@"]')).to_have_count(2)


@pytest.mark.device_args("--demo")
def test_live_layers(page, device):
    full(page)
    device.post("/api/show", {"scene": None})
    act(page, "scene:1").click()
    playing(device, {-1: 1})
    expect(page.locator('[data-ly-what="0"]')).to_have_text("Chase")
    # What is played goes to the layer that is picked, over the ones below.
    act(page, "layer:1").click()
    act(page, "effect:5@g1").click()
    asked(device, {"effect": 5}, group=1, layer=1)
    playing(device, {-1: 1})
    expect(page.locator('[data-ly-what="1"]')).not_to_have_text("Empty")
    page.locator('[data-lv-blend="1"]').select_option("add")
    type_in(lv(page, "layer_level:1")[1], "40")
    showing(device, layers=lambda v: v[1] == {"blend": "add", "level": 40})
    act(page, "layer:0").click()
    expect(act(page, "layer:1")).to_have_class(NEAR)
    expect(act(page, "effect:5@g1")).not_to_have_class(LIT)  # the cells are those of this layer

    # All of it is a scene more.
    act(page, "store").click()
    page.locator("#lv-name").fill("Two layers")
    page.locator('[data-lv-act="store-ok"]').click()
    until(lambda: device.get("/api/config")["scenes"][-1]["name"] == "Two layers", "it is stored")
    sc = device.get("/api/config")["scenes"][-1]
    assert [(p["layer"], p["group"]) for p in sc["parts"]] == [(0, -1), (1, 1)]
    assert sc["layers"][1] == {"blend": "add", "level": 40}
    page.locator('[data-ly-clear="1"]').click()
    playing(device, {}, layer=1)
    playing(device, {-1: 1})
    # No block for the layers, no layer picked out of sight.
    act(page, "layer:2").click()
    page.locator('[data-lv-page="simple"]').click()
    act(page, "palette:0@all").click()
    asked(device, {"palette": 0})


def test_live_picks_on_the_stage(page, device):
    for o in range(1, 8):
        device.post(f"/api/channel/{o}", {"protocol": "Off", "color_order": "GRB", "universe_start": 1, "dmx_start": 1,
                                          "gaps": [], "fixtures": fixtures([1, 10])})
    bars(device, 0, 1, 60)
    device.post("/api/groups", {"groups": [{"name": "Centre", "members": [[0, 0]]}, {"name": "Floor", "members": []},
                                           {"name": "All", "members": [[0, 0]]}]})
    page.reload()
    nav(page, "live")
    picked = lambda at: expect(act(page, f"pick@{at}").first).to_have_class(LIT)
    picked("all")
    page.locator("#lv-stage").click()  # its middle: the one bar, and its group
    picked("g0")
    act(page, "palette:0").click()
    asked(device, {"palette": 0}, group=0)
    page.locator("#lv-stage").click()  # again: the next one it is in, then everything
    picked("g2")
    page.locator("#lv-stage").click()
    picked("all")
    page.locator("#lv-stage").click()
    page.locator("#lv-stage").click(position={"x": 5, "y": 5})  # beside it: everything
    picked("all")


def test_live_turns_a_look_on_the_stage(page, device):
    small_stage(device)
    device.post("/api/scene/1", {"name": "Chase", "parts": [{"effect": 1}]})
    page.reload()
    full(page)
    dimmed = lambda k: float(lv(page, k)[0].evaluate("r => getComputedStyle(r).opacity")) < .5
    act(page, "scene:1").click()
    playing(device, {-1: 1})
    expect(act(page, "mode:each")).to_have_class(NEAR)
    act(page, "across:sweep").click()
    asked(device, {"across": "sweep"})
    expect(act(page, "across:sweep")).to_have_class(LIT)
    expect(act(page, "mode:each")).not_to_have_class(NEAR)
    assert [dimmed(k) for k in ("turn", "x", "y")] == [False, True, True]

    # On the stage itself. What was picked stays: that was no click.
    act(page, "pick@g0").first.click()
    act(page, "pick@all").first.click()
    pull(page, "#lv-stage", 0, 50)
    asked(device, {"across": "sweep", "turn": 90})
    expect(lv(page, "turn")[1]).to_have_value(re.compile("^90°"))
    expect(act(page, "pick@all").first).to_have_class(LIT)

    act(page, "across:circles").click()
    pull(page, "#lv-stage", 400, 0)
    asked(device, lambda s: (s["across"], s["x"]) == ("circles", 255))
    assert [dimmed(k) for k in ("turn", "x", "y")] == [True, False, False]
    type_in(lv(page, "x")[1], "0")
    asked(device, lambda s: s["x"] == 1)
    # One of the ways along the fixtures: the pattern is back on them.
    act(page, "mode:chain").click()
    asked(device, lambda s: s.get("mode") == "chain" and "across" not in s)
    until(lambda: arrow(page, "#lv-stage") is None, "nothing crosses the stage")
    act(page, "clear").click()
    asked(device, {})

    # The phaser alone: only with one. The pattern keeps its own way.
    act(page, "phaser_only").click()
    act(page, "across:radar").click()
    asked(device, {"across": "radar", "phaser_only": True})
    time.sleep(.2)
    assert arrow(page, "#lv-stage") is None
    act(page, "wave:ramp_up").click()
    until(lambda: arrow(page, "#lv-stage"), "the wave turns around its point")
    act(page, "mode:mirror").click()
    asked(device, {"across": "radar", "phaser_only": True, "wave": "ramp_up", "rate": 20, "spread": 16, "mode": "mirror"})
    act(page, "clear").click()
    # A fire starts upwards; and what plays, with its way, is a scene more.
    act(page, "effect:4").click()
    act(page, "across:sweep").click()
    asked(device, {"effect": 4, "across": "sweep", "turn": 270})
    act(page, "store").click()
    page.locator("#lv-name").fill("Up")
    page.locator('[data-lv-act="store-ok"]').click()
    until(lambda: device.get("/api/config")["scenes"][-1]["name"] == "Up", "it is stored")
    assert {k: device.get("/api/config")["scenes"][-1]["parts"][0].get(k) for k in ("effect", "across", "turn")} == \
        {"effect": 4, "across": "sweep", "turn": 270}


@pytest.mark.device_args("--demo")
def test_live_triggers(page, device):
    nav(page, "live")
    names = [g["name"] for g in device.get("/api/config")["triggers"]]
    expect(page.locator("#lv .trg")).to_have_count(len(names))
    before = device.get("/api/status")["show"]["rows"]
    until(lambda: sum(light(page, "#lv-stage")) > 0, "the stage draws")
    black, sparkle = names.index("Black"), names.index("Sparkle")

    def press(i):
        b = act(page, f"trigger:{i}").bounding_box()
        page.mouse.move(b["x"] + b["width"] / 2, b["y"] + b["height"] / 2)
        page.mouse.down()

    # One that is held: as long as the hand is on it, and no more. What plays
    # under it stays as it is.
    page.locator('[data-b="triggers"]').scroll_into_view_if_needed()
    press(black)
    showing(device, triggers=1 << black)
    expect(act(page, f"trigger:{black}")).to_have_class(re.compile(r"\bheld\b"))
    until(lambda: sum(light(page, "#lv-stage")) == 0, "dark")
    page.wait_for_timeout(3000)  # it is said again, or the box would let go of it
    showing(device, triggers=1 << black)
    page.mouse.up()
    showing(device, triggers=0, rows=before)
    until(lambda: sum(light(page, "#lv-stage")) > 0, "back")
    # The page left with a hand on one lets go.
    press(black)
    showing(device, triggers=1 << black)
    page.evaluate("window.dispatchEvent(new Event('blur'))")
    showing(device, triggers=0)
    page.mouse.up()
    # One that goes on until the next press.
    act(page, f"trigger:{sparkle}").click()
    showing(device, triggers=1 << sparkle)
    expect(act(page, f"trigger:{sparkle}")).to_have_class(LIT)
    act(page, f"trigger:{sparkle}").click()
    showing(device, triggers=0)
    act(page, f"trigger:{sparkle}").click()
    act(page, "stop").click()
    showing(device, triggers=0, rows=[])


@pytest.mark.device_args("--demo")
def test_triggers_are_edited_in_live(page, device):
    nav(page, "live")
    triggers = lambda: device.get("/api/config")["triggers"]
    n = len(triggers())
    page.locator('[data-lv-tune="triggers"]').click()
    page.locator("[data-tg-add]").click()
    expect(page.locator("#lv .trg.sel")).to_have_text(re.compile("New trigger"))
    ed = page.locator(".trg-ed")
    ed.locator('[data-tg="name"]').fill("Strobe L")
    ed.locator('[data-tg="what"]').select_option("1")
    ed.locator('[data-tg="pal"]').select_option("0")
    ed.locator('[data-tg-set="hold:once"]').click()
    ed.locator('[data-tg-grp="0"]').click()
    ed.locator('[data-tg-grp="2"]').click()
    type_in(ed.locator('.sl:has([data-tg="strobe"]) .val-in'), "12")
    type_in(ed.locator('.sl:has([data-tg="len"]) .val-in'), "1 s")
    type_in(ed.locator('.sl:has([data-tg="fout"]) .val-in'), "250 ms")
    ed.locator('[data-tg="mode"]').select_option("step")
    ed.locator('[data-tg="blend"]').select_option("add")
    want = {"name": "Strobe L", "mode": "once", "groups": 5, "effect": 1, "palette": 0, "strobe_hz": 12, "length": 1000,
            "fade_out": 250, "fixture_mode": "step", "blend": "add"}
    until(lambda: {k: triggers()[n].get(k) for k in want} == want, "the box has it all")
    expect(page.locator("#lv .trg.sel")).to_contain_text("Bars, Lines")
    # A scene, in place of an effect.
    ed.locator('[data-tg="what"]').select_option("s2")
    until(lambda: triggers()[n]["scene"] == 2, "a scene")
    expect(ed.locator('[data-tg="strobe"]')).to_have_count(0)
    # Its place in the list, a copy, and gone.
    ed.locator('[data-tg-move="-1"]').click()
    until(lambda: triggers()[n - 1]["name"] == "Strobe L", "moved")
    expect(page.locator("#lv .trg.sel")).to_contain_text("Strobe L")
    ed.locator("[data-tg-dup]").click()
    until(lambda: len(triggers()) == n + 2, "a copy")
    page.locator(".trg-ed [data-tg-del]").click()
    page.locator("[data-modal-confirm]").click()
    until(lambda: len(triggers()) == n + 1, "deleted")
    # Out of the editor, its pad plays again.
    page.locator('[data-lv-tune="triggers"]').click()
    expect(page.locator(".trg-ed")).to_have_count(0)
    act(page, f"trigger:{n - 1}").click()
    showing(device, triggers=1 << (n - 1))
    showing(device, triggers=0)  # once: it ends by itself


@pytest.mark.device_args("--demo")
def test_live_sliders_say_what_the_box_does(page, device):
    full(page)
    device.post("/api/show", {"scene": None})
    act(page, "scene:1").click()
    playing(device, {-1: 1})

    # The look: its own value is dim; a value of the hand's has a way back.
    row, field = lv(page, "speed")
    expect(row).to_have_class(re.compile(r"\bown\b"))
    expect(field).to_have_value("× 1")
    type_in(field, "2")
    asked(device, {"speed": 166})
    expect(field).to_have_value("× 1.99")
    expect(row).not_to_have_class(re.compile(r"\bown\b"))
    row.locator(".sl-reset").click()
    asked(device, {})
    expect(field).to_have_value("× 1")
    act(page, "wave:sin").click()
    type_in(lv(page, "rate")[1], "90 bpm")
    asked(device, {"wave": "sin", "rate": 30, "spread": 16})
    expect(lv(page, "rate")[1]).to_have_value("1.50 Hz · 90 BPM")

    # The levels: a group's, the box's; the one set elsewhere is shown.
    fader = page.locator('[data-lv="level@g1"]')
    fader.evaluate("f => f.scrollIntoView({block: 'center'})")
    b = fader.bounding_box()
    page.mouse.move(b["x"] + b["width"] / 2, b["y"] + 8)
    page.mouse.down()
    page.mouse.move(b["x"] + b["width"] / 2, b["y"] + b["height"] / 2, steps=6)
    page.mouse.up()
    showing(device, group_master=lambda m: 45 <= m[1] <= 55 and m[0] == 100)
    type_in(lv(page, "level@g0")[1], "30")
    showing(device, group_master=lambda m: m[0] == 30)
    type_in(lv(page, "level@all")[1], "40")
    showing(device, grand=40)
    device.post("/api/show", {"groups": [0], "master": 70})
    expect(lv(page, "level@g0")[1]).to_have_value("70 %")
    act(page, "dark@g0").click()
    showing(device, group_blackout=1, blackout=False)

    # The time: a tempo typed or tapped, frozen, the strobe, the fade.
    type_in(lv(page, "bpm")[1], "90.5")
    showing(device, bpm=90.5)
    act(page, "double").click()
    showing(device, bpm=181)
    act(page, "bpm").click()
    showing(device, bpm=120)
    page.evaluate("""() => { const b = document.querySelector('[data-lv-act="beat"]'); let n = 0;
        const tap = () => { b.dispatchEvent(new PointerEvent('pointerdown', {bubbles: true, button: 0, pointerId: 1}));
                            b.dispatchEvent(new MouseEvent('click', {bubbles: true})); if (++n < 5) setTimeout(tap, 400); };
        tap(); }""")
    showing(device, bpm=lambda v: 135 < v < 160)  # 150, as well as a page's clock taps
    act(page, "freeze").click()
    showing(device, freeze=True)
    type_in(lv(page, "strobe")[1], "2.5")
    showing(device, strobe_hz=2.5)
    type_in(lv(page, "fade")[1], "40 s")
    showing(device, fade_ms=25500)  # the longest there is
    type_in(lv(page, "fade")[1], "250 ms")
    showing(device, fade_ms=250)
    act(page, "fade").click()
    showing(device, fade_ms=device.get("/api/config")["global"]["scene_fade_ms"])
    page.keyboard.press("Escape")
    page.locator("#lv-shape-of").click()
    page.keyboard.press("b")
    showing(device, blackout=True)


@pytest.mark.device_args("--demo")
def test_live_colours_by_hand_join_the_list(page, device):
    nav(page, "live")
    device.post("/api/show", {"scene": None})
    act(page, "scene:1").click()
    playing(device, {-1: 1})
    pop = page.locator("[data-pop]")
    page.locator('[data-lv-hand="g0"]').click()
    expect(pop).to_contain_text("Bars")
    hexa = pop.locator("[data-whl-hex]")
    type_in(hexa, "00ff80")
    asked(device, lambda s: s["colors"][0] == "#00ff80", group=0)
    asked(device, {})
    before = len(device.get("/api/config")["palettes"])
    pop.locator('[data-lv-act="keep"]').click()
    asked(device, {"palette": before}, group=0)
    assert device.get("/api/config")["palettes"][before]["colors"][0] == "#00ff80"

    # On the wheel: pulled to its right edge, red at full.
    page.locator('[data-lv-hand="all"]').click()
    wheel = pop.locator("[data-whl-disc]")
    b = wheel.bounding_box()
    page.mouse.move(b["x"] + b["width"] / 2, b["y"] + b["height"] / 2)
    page.mouse.down()
    page.mouse.move(b["x"] + b["width"] / 2, b["y"] + 2, steps=5)
    page.mouse.up()
    first = asked(device, lambda s: "colors" in s)["rows"]
    color = next(r["set"]["colors"][0] for r in first if r["group"] == -1)
    r, g, bl = (int(color[k:k + 2], 16) for k in (1, 3, 5))
    assert r > 200 and min(g, bl) < 60, color
    pop.locator('[data-lv-act="palette:own@all"]').click()
    asked(device, {})


@pytest.mark.device_args("--demo")
def test_live_colours_of_the_list_are_edited_in_place(page, device):
    nav(page, "live")
    palettes = lambda: device.get("/api/config")["palettes"]
    act(page, "palette:0@all").click()
    asked(device, {"palette": 0})
    page.locator('[data-lv-tune="colors"]').click()
    page.locator('#lv .pad[data-lv-act="palette:0"]').click()
    pop = page.locator("[data-pop]")
    pop.locator("[data-pal-name]").fill("Rust")
    for field, v in (("r", 180), ("g", 60), ("b", 20)):
        type_in(pop.locator(f'[data-whl-n="{field}"]'), str(v))
    until(lambda: palettes()[0] == dict(palettes()[0], name="Rust", colors=["#b43c14"]), f"it is kept: {palettes()[0]}")
    asked(device, {"palette": 0})  # that was no press on its pad
    pop.locator("[data-pop-close]").click()
    expect(act(page, "palette:0")).to_contain_text("Rust")
    # A new one, then palettes of several colours on their own side.
    n = len(palettes())
    page.locator("[data-lv-newcol]").click()
    until(lambda: len(palettes()) == n + 1 and palettes()[n]["colors"] == ["#ffffff"], "a color more")
    expect(act(page, f"palette:{n}@all")).to_have_count(1)
    page.locator('[data-lv-many="1"]').click()
    expect(act(page, f"palette:{n}@all")).to_have_count(0)
    many = [i for i, p in enumerate(palettes()) if len(p["colors"]) > 1]
    expect(page.locator('#lv .mx-c[data-lv-act^="palette:"][data-lv-act$="@g0"]')).to_have_count(len(many) + 1)
    page.reload()
    nav(page, "live")
    expect(act(page, f"palette:{many[0]}")).to_be_visible()  # this browser shows the same side


@pytest.mark.device_args("--demo")
def test_live_blocks_are_moved_and_kept_in_the_box(page, device):
    nav(page, "live")
    names = lambda: page.locator("#lv-grid .lv-b").evaluate_all("l => l.map(b => b.getAttribute('data-b'))")
    kept = lambda: (device.get("/api/config")["live_layout"] or {}).get("simple")
    assert names() == ["stage", "triggers", "scenes", "colors", "effects", "levels"]
    # Folded: here only.
    page.locator('[data-b="stage"] [data-lv-fold]').click()
    expect(page.locator("#lv-stage")).to_be_hidden()
    assert kept() is None
    page.locator('[data-b="stage"] [data-lv-fold]').click()

    page.locator(".lv-head [data-lv-edit]").first.click()
    act(page, "scene:1").click(force=True)  # nothing plays while the blocks are moved
    page.locator('[data-b="scenes"] [data-lv-bmove="-1"]').click()
    until(lambda: kept() and [s.split(":")[0] for s in kept()][:3] == ["stage", "scenes", "triggers"], "moved")
    page.locator('[data-b="scenes"] [data-lv-bsize="-1"]').click()
    page.locator('[data-b="effects"] [data-lv-bdrop]').click()
    page.locator('[data-lv-badd="tempo"]').click()
    until(lambda: kept() == ["stage:12", "scenes:4", "triggers:6", "colors:12", "levels:12", "tempo:6"], f"{kept()}")
    # By its title, onto the top half of the stage: before it.
    page.locator("#pf-scroll").evaluate("s => s.scrollTop = 0")
    h, st = page.locator('[data-b="triggers"] .lv-bn').bounding_box(), page.locator('[data-b="stage"]').bounding_box()
    page.mouse.move(h["x"] + 60, h["y"] + 8)
    page.mouse.down()
    page.mouse.move(st["x"] + 300, st["y"] + 20, steps=6)
    page.mouse.up()
    until(lambda: kept()[:2] == ["triggers:6", "stage:12"], f"pulled: {kept()}")
    page.locator("#lv-add [data-lv-edit]").click()

    page.reload()
    nav(page, "live")
    assert names() == ["triggers", "stage", "scenes", "colors", "levels", "tempo"]
    playing(device, {2: 2})
    act(page, "scene:1").click()
    playing(device, {-1: 1})
    page.locator(".lv-head [data-lv-edit]").first.click()
    page.locator("[data-lv-breset]").click()
    until(lambda: device.get("/api/config")["live_layout"] is None, "as it was")
    assert names() == ["stage", "triggers", "scenes", "colors", "effects", "levels"]


# ── Live on a controller, and on the keyboard ────────────────────────────────

# A browser's MIDI as a page sees it, secure pages only: plug("name", …) plugs
# controllers in, midi(port, bytes…) is one of them talking, `heard` all they
# have been told. A "Midi Through" says back what it hears.
FAKE_MIDI = """(() => {
  if (!isSecureContext) return;
  const acc = { inputs: new Map(), outputs: new Map(), onstatechange: null };
  window.heard = [];
  window.midi = (i, ...bytes) => acc.inputs.get('i' + i).onmidimessage({ data: Uint8Array.from(bytes) });
  window.plug = (...names) => {
    acc.inputs.clear(); acc.outputs.clear();
    names.forEach((name, i) => {
      acc.inputs.set('i' + i, { id: 'i' + i, name, state: 'connected' });
      acc.outputs.set('o' + i, { id: 'o' + i, name, state: 'connected', send(d) {
        heard.push([i, ...d]); if (/Through/.test(name)) setTimeout(() => midi(i, ...d), 5); } });
    });
    if (acc.onstatechange) acc.onstatechange({});
  };
  Object.defineProperty(navigator, 'requestMIDIAccess', { value: () => Promise.resolve(acc) });
})()"""


@pytest.fixture
def desk(browser, device):
    """A browser with that MIDI; the box's page on its Live screen."""
    ctx = browser.new_context(viewport={"width": 1440, "height": 900}, accept_downloads=True)
    ctx.add_init_script(FAKE_MIDI)
    ctx.set_default_timeout(8000)
    errors = []
    ctx.on("weberror", lambda e: errors.append(str(e.error)))
    pg = ctx.new_page()
    pg.goto(device.url + "/")
    nav(pg, "live")
    expect(act(pg, "scene:0")).to_be_visible()
    yield pg
    ctx.close()
    assert not errors, f"JavaScript errors: {errors}"


def plug(pg, *names):
    pg.evaluate("n => plug(...n)", list(names))
    pg.locator('.lv-head [data-midi="map"]').click()
    if pg.locator('[data-midi="connect"]').count():
        pg.locator('[data-midi="connect"]').click()
    expect(pg.locator("#lv-midi")).to_contain_text(names[0])
    pg.locator('#lv-midi [data-midi="map"]').click()


def midi(pg, *msgs):
    pg.evaluate("ms => ms.forEach(m => midi(...m))", [list(m) for m in msgs])


def lamp(pg, note):
    """How an APC mini has been told to light it: the status byte, the colour."""
    return pg.evaluate("n => { const m = heard.filter(h => h[2] === n && h[1] < 0xB0).pop(); return m && [m[1], m[3]]; }", note)


def lamps(pg, **want):
    until(lambda: all(lamp(pg, int(n[1:])) == v for n, v in want.items()),
          f"{want}: {({n: lamp(pg, int(n[1:])) for n in want})}")


@pytest.mark.device_args("--demo")
def test_an_apc_mini_plays_live_as_it_comes(desk, device):
    device.post("/api/show", {"scene": None})
    plug(desk, "APC mini mk2 Control", "APC mini mk2 Notes")
    # From the top: scenes, palettes, effects, each pad in its colour, dim; the
    # layers and the tempo, then the triggers.
    lamps(desk, n57=[0x90, 96], n40=[0x90, 5], n25=[0x90, 3], n0=[0x90, 3], n49=[0x90, 0])
    midi(desk, (0, 0x90, 57, 127), (0, 0x80, 57, 0))
    playing(device, {-1: 1})
    lamps(desk, n57=[0x96, 96], n25=[0x96, 3])  # it plays, and so does its effect
    midi(desk, (1, 0x90, 58, 127), (0, 0x90, 55, 127))  # its keyboard port, and a pad with no scene: nothing
    midi(desk, (0, 0x90, 57, 127), (0, 0x90, 57, 0))
    playing(device, {})
    lamps(desk, n57=[0x90, 96])
    midi(desk, (0, 0x90, 57, 127), (0, 0x90, 57, 0))
    playing(device, {-1: 1})

    # Under the faders the groups, as on the screen: a round button picks one.
    midi(desk, (0, 0x90, 100, 127), (0, 0x90, 100, 0), (0, 0x90, 41, 127), (0, 0x90, 41, 0))
    asked(device, {"palette": 1}, group=0)
    expect(act(desk, "pick@g0").first).to_have_class(LIT)
    lamps(desk, n100=[0x90, 1], n101=[0x90, 0], n41=[0x96, 9])
    midi(desk, (0, 0x90, 113, 127), (0, 0x90, 113, 0))
    expect(act(desk, "pick@all").first).to_have_class(LIT)

    # A fader has its value once it has met it; it says where it is until then.
    level = desk.locator('[data-lv="level@g1"]')
    midi(desk, (0, 0xB0, 49, 30), (0, 0xB0, 49, 40))
    expect(desk.locator("#lv-say")).to_contain_text("raise it to 100 %")
    expect(level).to_have_class(re.compile(r"\bwait\b"))
    midi(desk, (0, 0xB0, 49, 100), (0, 0xB0, 49, 125), (0, 0xB0, 49, 64))
    showing(device, group_master=lambda m: m[1] == 50 and m[0] == 100)
    expect(level).not_to_have_class(re.compile(r"\bwait\b"))
    time.sleep(0.7)
    device.post("/api/show", {"groups": [1], "master": 90})  # moved by something else: lost again
    expect(level).to_have_class(re.compile(r"\bwait\b"))
    midi(desk, (0, 0xB0, 49, 60))
    time.sleep(0.2)
    showing(device, group_master=lambda m: m[1] == 90)

    # The faders past the groups, and with Shift all of them: the look.
    midi(desk, (0, 0xB0, 55, 64), (0, 0xB0, 55, 90))
    asked(device, lambda s: s.get("speed") == 181)
    midi(desk, (0, 0x90, 122, 127), (0, 0xB0, 48, 0), (0, 0x80, 122, 0))
    showing(device, group_master=lambda m: m[0] == 100)

    # Any screen will do: a trigger as long as the pad is held; unplugged with a
    # finger on it, it lets go.
    nav(desk, "effects")
    midi(desk, (0, 0x90, 0, 127))
    showing(device, triggers=1)
    lamps(desk, n0=[0x96, 3])
    midi(desk, (0, 0x80, 0, 0))
    showing(device, triggers=0)
    midi(desk, (0, 0x90, 112, 127), (0, 0x80, 112, 0))
    showing(device, blackout=True)
    midi(desk, (0, 0x90, 112, 127), (0, 0x80, 112, 0), (0, 0x90, 1, 127))
    showing(device, blackout=False, triggers=2)
    desk.evaluate("plug()")
    showing(device, triggers=0)

    # The first model: other numbers, three colours.
    desk.evaluate("heard.length = 0; plug('APC MINI')")
    lamps(desk, n57=[0x90, 1], n56=[0x90, 5], n40=[0x90, 3], n83=[0x90, 1])
    midi(desk, (0, 0x90, 89, 127), (0, 0x80, 89, 0))  # Stop all clips
    showing(device, rows=[])


@pytest.mark.device_args("--demo")
def test_what_a_control_does_is_learned(desk, device):
    device.post("/api/show", {"scene": None})
    plug(desk, "nanoKONTROL2")
    learned = lambda: device.get("/api/config")["midi"]
    panel, piano = desk.locator("#lv-midi"), desk.locator('.lv-head [data-midi="map"]')
    piano.click()
    expect(panel.locator(".apc")).to_have_count(0)  # drawn when there is one

    # The screen, then the controller; or the other way round. What moves with
    # the map open plays nothing.
    desk.locator('.sl:has([data-lv="level@all"])').click()
    expect(panel).to_contain_text("Master")
    midi(desk, *[(0, 0xB0, 7, v) for v in range(0, 90, 6)])
    until(lambda: learned() == ["cc:0:7 level@all"], "the fader has the master")
    midi(desk, (0, 0x99, 36, 100), (0, 0x89, 36, 0))
    act(desk, "trigger:0").click()
    until(lambda: learned()[1:] == ["note:9:36 trigger:0"], "the pad has its strobe")
    expect(act(desk, "trigger:0")).to_have_attribute("data-tag", "N36 (10) · Num 1")
    act(desk, "palette:3@g1").click()  # a cell: that color on that group
    desk.keyboard.press("q")
    until(lambda: learned()[2:] == ["key:20 palette:3@g1"], "a key of the keyboard")
    desk.keyboard.press("b")
    panel.locator('[data-midi="none"]').click()
    until(lambda: learned()[3:] == ["key:5 none"], "B does nothing any more")
    showing(device, grand=100, blackout=False, rows=[])
    panel.locator('[data-midi="map"]').click()

    # They do it, after a reload too.
    desk.reload()
    nav(desk, "live")
    plug(desk, "nanoKONTROL2")
    act(desk, "scene:1").click()
    playing(device, {-1: 1})
    midi(desk, (0, 0x99, 36, 100))
    showing(device, triggers=1)
    expect(act(desk, "trigger:0")).to_have_class(re.compile(r"\bheld\b"))
    midi(desk, (0, 0x89, 36, 0))
    showing(device, triggers=0)
    midi(desk, (0, 0xB0, 7, 110), (0, 0xB0, 7, 127), (0, 0xB0, 7, 32))
    showing(device, grand=25)
    desk.keyboard.press("b")
    desk.keyboard.press("q")
    asked(device, {"palette": 3}, group=1)
    showing(device, blackout=False)
    # A fader with a motor, a ring of lights: told what something else has set.
    time.sleep(0.7)
    device.post("/api/show", {"master": 80})
    until(lambda: desk.evaluate("heard.filter(h => h[1] === 0xB0 && h[2] === 7).pop()") == [0, 0xB0, 7, 102], "the fader is told")

    # A group that goes takes its links with it, and the next ones move up.
    device.post("/api/midi", {"midi": ["key:20 palette:3@g1", "key:5 none", "cc:0:8 level@g2", "cc:0:7 level@all"]})
    desk.reload()
    nav(desk, "groups")
    desk.locator('[data-grp-row="1"]').click()
    desk.locator("[data-grp-del]").click()
    save(desk)
    until(lambda: sorted(learned()) == ["cc:0:7 level@all", "cc:0:8 level@g1", "key:5 none"], f"{learned()}")

    # Back to what it does by itself, or to nothing.
    nav(desk, "live")
    piano.click()
    panel.locator('.lv-map[data-midi="key:5"]').click()
    expect(panel.locator('[data-midi="drop"]')).to_have_text("Default")
    panel.locator('[data-midi="drop"]').click()
    until(lambda: len(learned()) == 2, "B is itself again")
    desk.on("dialog", lambda d: d.accept())
    panel.locator('[data-midi="drop-all"]').click()
    until(lambda: learned() == [], "all forgotten")


@pytest.mark.device_args("--demo")
def test_a_port_that_answers_with_what_it_is_told(desk, device):
    # Linux has one that passes on what it hears: the light of a pad must not
    # press the pad.
    device.post("/api/midi", {"midi": ["note:0:40 scene:1"]})
    desk.reload()
    nav(desk, "live")
    plug(desk, "Midi Through Port-0")
    midi(desk, (0, 0x90, 40, 90), (0, 0x80, 40, 0))
    until(lambda: desk.evaluate("heard.some(h => h[1] === 0x90 && h[2] === 40 && h[3] === 127)"), "its light is on")
    time.sleep(0.4)
    playing(device, {-1: 1})


@pytest.mark.device_args("--demo")
def test_the_keyboard_plays_live(page, device):
    nav(page, "live")
    page.keyboard.press("2")
    playing(device, {-1: 1})
    page.keyboard.down("Numpad1")
    showing(device, triggers=1)
    expect(act(page, "trigger:0")).to_have_class(re.compile(r"\bheld\b"))
    page.keyboard.up("Numpad1")
    showing(device, triggers=0)
    page.keyboard.press("b")
    showing(device, blackout=True)
    page.keyboard.press("b")
    showing(device, blackout=False)
    act(page, "palette:3").click()  # the space bar taps, whatever was clicked last
    for _ in range(5):
        page.keyboard.press(" ")
        page.wait_for_timeout(400)
    showing(device, bpm=lambda v: 130 < v < 160)
    asked(device, {"palette": 3})
    # Not what is typed in a field, nor on another screen.
    type_in(lv(page, "level@all")[1], "42")
    showing(device, grand=42)
    page.locator('[data-b="stage"] .lv-bt').click()
    nav(page, "effects")
    page.keyboard.press("b")
    page.keyboard.press("3")
    time.sleep(0.3)
    showing(device, blackout=False)
    playing(device, {-1: 1})


SITE = "https://lefix2.github.io/pixfrog/midi.html"


@pytest.mark.device_args("--demo")
def test_the_link_window_brings_midi_to_a_box(desk, device):
    # By its name on the network a box's page is not a secure one, and gets no
    # MIDI: the page of the site has it, and hands it over once it has been told to.
    ctx = desk.context
    html = urllib.request.urlopen(device.url + "/").read()
    if html[:2] == b"\x1f\x8b":
        import gzip
        html = gzip.decompress(html)
    ctx.route("https://lefix2.github.io/**", lambda r: r.fulfill(body=html, content_type="text/html")
              if r.request.url == SITE else r.abort())
    box = f"http://pixbox.local:{device.port}"
    pg = ctx.new_page()
    pg.goto(box + "/")
    assert pg.evaluate("isSecureContext") is False
    nav(pg, "live")
    pg.locator('.lv-head [data-midi="map"]').click()
    with ctx.expect_page() as opened:
        pg.locator('[data-midi="connect"]').click()
    link = opened.value
    assert link.url == SITE
    link.evaluate("plug('APC mini mk2')")
    expect(link.locator("#link-txt")).to_contain_text(f"({box}) asks for the MIDI controllers")
    expect(pg.locator("#lv-midi")).not_to_contain_text("APC mini mk2")
    link.locator("#link-go").click()
    expect(pg.locator("#lv-midi")).to_contain_text("APC mini mk2")
    expect(link.locator("#link-txt")).to_have_text("APC mini mk2 → pixfrog-stage")
    pg.locator('#lv-midi [data-midi="map"]').click()
    midi(link, (0, 0x90, 57, 127), (0, 0x80, 57, 0))
    playing(device, {-1: 1})
    lamps(link, n57=[0x96, 96])
    # The box's page opened again finds it by itself; the window gone, it knows.
    pg.reload()
    nav(pg, "live")
    expect(pg.locator('.lv-head [data-midi="map"]')).to_have_class(re.compile(r"\bnear\b"))
    midi(link, (0, 0x90, 58, 127), (0, 0x80, 58, 0))
    playing(device, {-1: 2})
    link.close()
    expect(pg.locator('.lv-head [data-midi="map"]')).not_to_have_class(re.compile(r"\bnear\b"))
    # Nobody else's page gets the controllers, nor plays the box.
    ctx.route("https://elsewhere.example/**", lambda r: r.fulfill(body="<p>hello</p>", content_type="text/html"))
    other = ctx.new_page()
    other.goto("https://elsewhere.example/")
    with ctx.expect_page() as opened:
        other.evaluate(f"void (window.w = open('{SITE}'))")
    asked = opened.value
    expect(asked.locator("#link-txt")).to_contain_text("Waiting for the page of the box")
    other.evaluate("""() => { window.got = []; addEventListener('message', e => got.push(e.data));
        setInterval(() => w.postMessage({pf: 'midi', box: 'x', lang: 'en'}, '*'), 100); }""")
    expect(asked.locator("#link-txt")).to_contain_text("(https://elsewhere.example) asks")
    asked.evaluate("plug('APC mini mk2')")
    time.sleep(1.2)
    assert not [m for m in other.evaluate("got") if "ports" in m or "in" in m]
    with ctx.expect_page() as opened:
        other.evaluate(f"void (window.b = open('{box}/'))")
    mine = opened.value
    nav(mine, "live")
    other.evaluate("""() => { b.postMessage({pf: 'midi', here: 1}, '*'); b.postMessage({pf: 'midi', ports: [['a', 'APC mini mk2']]}, '*');
        b.postMessage({pf: 'midi', in: ['a', 0x90, 59, 127]}, '*'); }""")
    time.sleep(0.5)
    playing(device, {-1: 2})
    expect(mine.locator('.lv-head [data-midi="map"]')).not_to_have_class(re.compile(r"\bnear\b"))


@pytest.mark.device_args("--demo")
def test_a_saved_page_links_midi_without_internet(desk, device, tmp_path):
    ctx = desk.context
    box = f"http://pixbox.local:{device.port}"
    pg = ctx.new_page()
    pg.goto(box + "/")
    nav(pg, "live")
    pg.locator('.lv-head [data-midi="map"]').click()
    with pg.expect_download() as d:
        pg.locator('[data-midi="file"]').click()
    d.value.save_as(tmp_path / d.value.suggested_filename)
    pg.close()
    link = ctx.new_page()
    link.goto((tmp_path / "pixfrog-midi.html").as_uri())
    link.evaluate("plug('APC mini mk2')")
    expect(link.locator("#link-go")).to_have_text(f"Open {box}")
    asked = []
    ctx.on("dialog", lambda dlg: (asked.append(dlg.message), dlg.accept()))
    with ctx.expect_page() as opened:
        link.locator("#link-go").click()
    pg = opened.value
    nav(pg, "live")
    expect(pg.locator('.lv-head [data-midi="map"]')).to_have_class(re.compile(r"\bnear\b"))
    assert asked == ["Use the MIDI controllers offered by a page saved on this computer?"]
    midi(link, (0, 0x90, 57, 127), (0, 0x80, 57, 0))
    playing(device, {-1: 1})
    lamps(link, n57=[0x96, 96])
    pg.reload()  # asked once
    nav(pg, "live")
    expect(pg.locator('.lv-head [data-midi="map"]')).to_have_class(re.compile(r"\bnear\b"))
    assert len(asked) == 1


def test_the_link_page_stays_without_internet(browser, tmp_path):
    import functools
    import http.server
    import shutil
    import threading
    shutil.copy(os.path.join(FIRMWARE_DIR, "components", "web_config", "src", "web_ui.html"), tmp_path / "midi.html")
    shutil.copy(os.path.join(FIRMWARE_DIR, "..", ".github", "pages", "midi-sw.js"), tmp_path)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(tmp_path)))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    ctx = browser.new_context()
    try:
        pg = ctx.new_page()
        pg.goto(f"http://127.0.0.1:{srv.server_port}/midi.html")
        expect(pg.locator("#link-txt")).to_contain_text("This page links a MIDI controller to a pixfrog")
        pg.evaluate("navigator.serviceWorker.ready.then(() => 1)")
        until(lambda: pg.evaluate("caches.match('midi.html').then(r => !!r)"), "the page is kept")
        srv.shutdown()
        srv.server_close()
        pg.goto(f"http://127.0.0.1:{srv.server_port}/midi.html?again")
        expect(pg.locator("#link-txt")).to_contain_text("This page links a MIDI controller to a pixfrog")
    finally:
        ctx.close()


@pytest.mark.device_args("--demo")
def test_what_is_set_by_hand_shows_on_every_screen(page, device):
    chip = page.locator("#hdr-show")
    expect(chip).to_be_hidden()
    nav(page, "live")
    type_in(lv(page, "level@all")[1], "60")
    showing(device, grand=60)
    nav(page, "effects")
    expect(chip).to_have_text("Master 60 %")
    device.post("/api/show", {"blackout": True})
    expect(chip).to_have_text("BLACKOUT")
    chip.click()
    expect(page.locator('[data-screen="live"]')).to_be_visible()
    expect(chip).to_be_hidden()  # it says so itself
    page.locator("#sh-bo").click()
    showing(device, blackout=False)


@pytest.mark.device_args("--demo", "--v2")
def test_the_page_on_a_phone(browser, device):
    device.post("/api/global", {"lang": 1})  # French: its words are longer
    ctx = browser.new_context(viewport={"width": 390, "height": 844}, has_touch=True, is_mobile=True)
    errors = []
    try:
        pg = ctx.new_page()
        pg.on("pageerror", lambda e: errors.append(str(e)))
        pg.goto(device.url + "/")

        def open_screen(name):
            pg.locator("#pf-menu-btn").tap()
            pg.locator(f'div[data-nav="{name}"]').tap()
            expect(pg.locator(f'[data-screen="{name}"]')).to_be_visible()
            expect(pg.locator("#pf-side")).to_be_hidden()

        for screen in pg.evaluate("[...document.querySelectorAll('div[data-nav]')].map(e => e.getAttribute('data-nav'))"):
            open_screen(screen)
            for width in (320, 360, 390):
                pg.set_viewport_size({"width": width, "height": 844})
                wide = pg.evaluate("""() => { const s = document.getElementById('pf-scroll');
                    return [document.documentElement.scrollWidth - innerWidth, s.scrollWidth - s.clientWidth]; }""")
                assert max(wide) <= 1, f"{screen} is wider than a phone of {width}: {wide}"

        # Live: its blocks one under the other, the blackout always there.
        open_screen("live")
        pg.locator('[data-lv-page="full"]').tap()
        for block in ("colors", "shape", "levels", "tempo", "scenes"):
            part = pg.locator(f'[data-b="{block}"]')
            part.evaluate("e => e.scrollIntoView()")
            assert part.bounding_box()["width"] > 340
            box = pg.locator("#sh-bo").bounding_box()
            assert 0 < box["y"] and box["y"] + box["height"] < 300
        # What a controller does here, above: the page goes up to it.
        pg.locator('.lv-head [data-midi="map"]').tap()
        expect(pg.locator("#lv-midi .eyebrow").first).to_be_in_viewport()
        pg.locator('#lv-midi [data-midi="map"]').tap()
        # A finger that scrolls over the pads plays nothing; a tap does.
        act(pg, "scene:4").tap()
        playing(device, {-1: 4})
        type_in(lv(pg, "level@g2")[1], "25")
        showing(device, group_master=lambda m: m[2] == 25)
        pg.locator("#sh-bo").tap()
        showing(device, blackout=True)
    finally:
        ctx.close()
    assert not errors, errors


@pytest.mark.device_args("--demo", "--v2")
def test_labels_stay_inside_their_buttons(page, device):
    """In French, the longer of the two languages: a laptop, a tablet, a phone."""
    device.post("/api/global", {"lang": 1})
    page.reload()
    screens = page.evaluate("[...document.querySelectorAll('div[data-nav]')].map(e => e.getAttribute('data-nav'))")
    out = """() => [...document.querySelectorAll('button')].filter(b => b.offsetWidth).flatMap(b => {
        const box = b.getBoundingClientRect(), found = [], texts = document.createTreeWalker(b, NodeFilter.SHOW_TEXT);
        for (let n; (n = texts.nextNode());) {
            const r = document.createRange(), p = n.parentElement;
            r.selectNodeContents(n);
            const at = r.getBoundingClientRect(), cut = getComputedStyle(p).textOverflow === 'ellipsis';
            if (at.width && (cut ? p.scrollWidth > p.clientWidth + 1 : at.left < box.left || at.right > box.right))
                found.push(n.textContent);
        }
        return found; })"""
    for width in (1280, 1024, 390, 320):
        page.set_viewport_size({"width": width, "height": 900})
        for i, screen in enumerate(screens):
            page.goto(f"{device.url}/?{i}#{screen}")
            expect(page.locator(f'[data-screen="{screen}"]')).to_be_visible()
            page.evaluate("document.fonts.ready.then(() => null)")
            assert page.evaluate(out) == [], f"{screen} at {width}"


def test_control_editor_preset_and_save(page, device):
    nav(page, "control")
    page.locator('[data-ct-preset="full"]').click()
    rows = page.locator("[data-ct-row]")
    expect(rows).to_have_count(15)
    expect(page.locator("#ct-foot")).to_contain_text("16 ch")
    page.locator('[data-ct-fn="4"]').select_option("trigger")
    page.locator('[data-ct-idx="4"]').select_option("2")
    page.locator('[data-ct-fn="5"]').select_option("bank")  # the effect, picked in the bank
    page.locator('[data-ct-layer="5"]').select_option("1")
    page.locator('[data-ct-fn="6"]').select_option("layer")
    page.locator('[data-ct-layer="6"]').select_option("3")
    expect(page.locator("[data-ct-tgt]")).to_have_count(0)  # no group: everything
    expect(page.locator('[data-ct-fn="5"] option:checked')).to_have_text("Effect of the bank")
    page.locator("#ct-en").check(force=True)
    page.locator("#ct-uni").fill("77")
    save(page)
    c = device.get("/api/config")["control"]
    assert c["enabled"] and c["universe"] == 77 and len(c["slots"]) == 15
    assert c["slots"][3:7] == [{"fn": "scene", "group": -1, "index": 0, "fine": False, "layer": 0},
                               {"fn": "trigger", "group": -1, "index": 2, "fine": False, "layer": 0},
                               {"fn": "bank", "group": -1, "index": 0, "fine": False, "layer": 1},
                               {"fn": "layer", "group": -1, "index": 0, "fine": False, "layer": 3}]
    expect(page.locator("#ct-state")).to_contain_text("waiting")


def test_control_channel_aimed_at_a_group(page, device):
    device.post("/api/groups", {"groups": [{"name": "Top", "members": [[0, 0]]}]})
    page.reload()
    nav(page, "control")
    page.locator('[data-ct-preset="simple"]').click()
    page.locator('[data-ct-tgt="3"]').select_option("0")  # the Scene channel on Top
    page.locator("#ct-en").check(force=True)
    save(page)
    sl = device.get("/api/config")["control"]["slots"][3]
    assert sl["fn"] == "scene" and sl["group"] == 0


def test_control_overlap_and_overflow_warnings(page, device):
    nav(page, "control")
    page.locator("#ct-en").check(force=True)
    page.locator("#ct-uni").fill("1")  # channel 1's universe
    expect(page.locator("#ct-warn")).to_contain_text("also feeds channel 1")
    page.locator("#ct-addr").fill("510")  # 6 channels from 510 pass 512
    expect(page.locator("#ct-warn")).to_contain_text("past DMX channel 512")


def test_patch_overlaps_come_from_the_box(page, device):
    # Outputs 1 and 2 on the same channels 21-30 of U5, the desk on output 1's.
    device.post("/api/channel/0", {"protocol": "WS2815", "fixtures": fixtures([1, 10]), "universe_start": 5, "dmx_start": 1})
    device.post("/api/channel/1", {"protocol": "WS2815", "fixtures": fixtures([1, 10]), "universe_start": 5, "dmx_start": 21})
    device.post("/api/control", {"enabled": True, "universe": 5, "address": 1})
    clashes = device.get("/api/config")["patch_clashes"]
    assert {"a": {"output": 0, "range": "pixels"}, "b": {"output": 1, "range": "pixels"},
            "universe": 5, "address": 21, "channels": 10} in clashes
    page.reload()
    nav(page, "patch")
    expect(page.locator("#patch-overlap")).to_contain_text("overlaps")
    expect(page.locator("#patch-mount [data-clash]")).to_have_count(3)  # both outputs, the desk
    nav(page, "pixpatch")
    expect(page.locator('[data-screen="pixpatch"] [data-dp-clash]')).to_contain_text("Output 2 pixels share 10 ch from U5 · 21")
    nav(page, "control")
    expect(page.locator("#ct-warn")).to_contain_text("The control channels overlap Output 1 pixels")
    # Moved apart: nothing shared any more.
    device.post("/api/channel/1", {"dmx_start": 31})
    device.post("/api/control", {"enabled": True, "universe": 6, "address": 1})
    page.reload()
    nav(page, "patch")
    expect(page.locator("#patch-overlap")).to_have_text("no overlap detected")
    expect(page.locator("#patch-mount [data-clash]")).to_have_count(0)
    nav(page, "pixpatch")
    expect(page.locator('[data-screen="pixpatch"] [data-dp-clash]')).to_be_hidden()


def test_auto_patch_places_the_control_universe_first(page, device):
    navs = page.locator("aside div[data-nav]").evaluate_all("els => els.map(e => e.dataset.nav)")
    assert navs.index("patch") == navs.index("pixpatch") + 1  # the blocks' order, auto-patch last
    device.post("/api/control", {"enabled": True, "universe": 300, "address": 40})
    before = device.get("/api/config")["channels"]
    lowest = min(c["universe_start"] for c in before if c["protocol"] != "Off")
    page.reload()
    nav(page, "patch")
    # The first universe starts where the patch starts today; set it to 0·0·0.
    expect(page.locator("#ap-uni-flat")).to_have_text(str(min(lowest, 300)))
    for f in ("#ap-net", "#ap-sub", "#ap-uni"):
        page.locator(f).fill("0")
    expect(page.locator("#ap-uni-flat")).to_have_text("0")
    page.locator('[data-action="autopatch"]').click()
    expect(page.locator("#patch-mount")).to_contain_text("DMX control")
    cfg = device.get("/api/config")
    first = min(c["universe_start"] for c in cfg["channels"] if c["protocol"] != "Off")
    assert cfg["control"]["universe"] == 0 and cfg["control"]["address"] == 1  # the first block, at the base
    assert first == 1
    # The sheet reads by block, each sorted by universe: the control universe on top.
    rows = page.locator("#patch-mount").inner_text()
    assert rows.index("CONTROL UNIVERSE") < rows.index("PIXELS")
    expect(page.locator("#patch-mount")).to_contain_text("U0")


def test_auto_patch_compact_whole_pixels_and_per_output_layout(page, device):
    nav(page, "pixpatch")
    page.locator("#cd-pack").select_option("fixture")
    save(page)
    assert device.get("/api/config")["channels"][0]["packing"] == "fixture"
    page.locator("#cd-pack").select_option("colour")  # one colour a bar
    save(page)
    assert device.get("/api/config")["channels"][0]["packing"] == "colour"
    device.post("/api/channel/1", {"protocol": "WS2815", "fixtures": fixtures([1, 50])})  # a second output
    page.reload()
    nav(page, "patch")
    page.locator("#ap-place").select_option("compact")
    page.locator("#ap-pack").select_option("whole")
    page.locator('[data-action="autopatch"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("universes")
    chans = device.get("/api/config")["channels"]
    assert all(c["packing"] == "whole" for c in chans)
    # Compact: output 2 follows output 1 inside its universe.
    assert chans[1]["universe_start"] == chans[0]["universe_start"] + chans[0]["universes"] - 1
    assert chans[1]["dmx_start"] > 1
    expect(page.locator("#patch-pool")).to_contain_text("/ 72")
    expect(page.locator("#patch-mount")).to_contain_text("whole px")


def test_auto_patch_places_an_unsaved_control_universe(page, device):
    nav(page, "control")
    page.locator("#ct-en").check(force=True)  # enabled, not saved yet (universe 100)
    nav(page, "patch")
    page.locator("[data-modal-confirm]").click()  # leaving the screen saves it first
    page.locator('[data-action="autopatch"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("universes")
    c = device.get("/api/config")["control"]
    assert c["enabled"] and c["universe"] != 100 and c["address"] == 1
    nav(page, "control")
    expect(page.locator("#ct-uni")).to_have_value(str(c["universe"]))  # no stale 100 to save back


def test_fixture_profile_download(page, device):
    nav(page, "control")
    with page.expect_download() as dl:
        page.locator("#ct-fixture").click()
    assert dl.value.suggested_filename == "pixfrog-control.json"
    profile = json.loads(open(dl.value.path()).read())
    assert profile["modes"][0]["channels"][:2] == ["Master", "Master fine"]


def test_scene_fade_setting(page, device):
    nav(page, "auto")
    page.locator("#s-fade").fill("1.5")
    save(page)
    assert device.get("/api/config")["global"]["scene_fade_ms"] == 1500


# ── FSEQ playlist ────────────────────────────────────────────────────────────


def _playlist(device):
    return device.get("/api/fseq/playlist")


def _wait(pred):
    for _ in range(40):
        if pred():
            return True
        time.sleep(0.05)
    return pred()


def test_fseq_playlist_build_reorder_and_options(page, device):
    nav(page, "fseq")
    expect(page.locator("#pl-mount")).to_contain_text("Empty")
    page.locator('[data-fseq-add="show.fseq"]').click()
    page.locator('[data-fseq-add="loop.fseq"]').click()
    assert _wait(lambda: len(_playlist(device)["items"]) == 2)
    page.locator('[data-pl-up="1"]').click()  # loop.fseq first
    assert _wait(lambda: _playlist(device)["items"][0]["name"] == "loop.fseq")
    # The list re-renders from the save's answer: edit the new rows, not the old.
    expect(page.locator('[data-pl-row="0"]')).to_contain_text("loop.fseq")
    rep = page.locator('[data-pl-repeat="1"]')
    rep.fill("3")
    rep.dispatch_event("change")
    assert _wait(lambda: _playlist(device)["items"][1]["repeat"] == 3)
    expect(page.locator('[data-pl-repeat="1"]')).to_have_value("3")
    page.locator("#pl-loop").check()
    expect(page.locator("#pl-loop")).to_be_checked()
    assert _wait(lambda: _playlist(device)["loop"])
    nav(page, "auto")  # what plays at startup sits with the automations
    page.locator("#pl-auto").check()
    nav(page, "fseq")
    assert _wait(lambda: _playlist(device)["loop"] and _playlist(device)["autostart"])
    page.locator('[data-pl-del="0"]').click()
    assert _wait(lambda: [i["name"] for i in _playlist(device)["items"]] == ["show.fseq"])
    page.locator('[data-action="pl-play"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("playlist")


def test_fseq_play_a_file_in_a_loop(page, device):
    nav(page, "fseq")
    page.locator("#fseq-loop").check()
    page.locator('[data-fseq-play="show.fseq"]').click()
    expect(page.locator('[data-live="save-state"]')).to_contain_text("show.fseq")
    assert device.get("/api/status")["fseq"]["loop"] is True


# ── live status over a WebSocket ─────────────────────────────────────────────


def test_status_arrives_over_the_websocket_and_polling_stands_down(page, device):
    frames = []
    page.on("websocket", lambda ws: ws.on(
        "framereceived", lambda f: frames.append(f) if isinstance(f, str) else None))
    page.reload()
    expect(page.locator("[data-screen-title]")).to_have_text("Dashboard")
    for _ in range(60):
        if frames:
            break
        page.wait_for_timeout(100)
    assert frames, "no status pushed over /api/ws"
    assert '"type":"status"' in frames[-1]
    polls = []
    page.on("request", lambda r: polls.append(r.url) if r.url.endswith("/api/status") else None)
    page.wait_for_timeout(3500)
    assert len(polls) <= 1, f"polling kept going while pushes arrive: {polls}"


def test_a_tab_in_the_background_asks_for_no_leds(page, device):
    said = []
    page.on("websocket", lambda ws: ws.on(
        "framesent", lambda f: said.append(f) if isinstance(f, str) else None))

    def last_said(what):
        for _ in range(60):
            if said[-1:] == [what]:
                return
            page.wait_for_timeout(100)  # lets the events of the page in
        raise AssertionError(f"{what} expected, the page said {said}")

    page.reload()
    nav(page, "stage")
    last_said("leds 1")
    hide = """on => { Object.defineProperty(document, 'hidden', {value: on, configurable: true});
                      document.dispatchEvent(new Event('visibilitychange')); }"""
    page.evaluate(hide, True)
    last_said("leds 0")
    page.evaluate(hide, False)
    last_said("leds 1")


@pytest.mark.device_args("--demo")
def test_dashboard_tiles_draw_the_pushed_output_preview(page, device):
    # --demo plays Rainbow on outputs 5-6 and renders it: their tiles' strips
    # fill with colour; output 8 is Off and has no strip.
    lit = page.locator('canvas[data-preview="4"]')
    for _ in range(50):
        if lit.evaluate("c => c.width") > 1:
            break
        page.wait_for_timeout(100)
    px = lit.evaluate("""c => {
        const d = c.getContext('2d').getImageData(0, 0, c.width, 1).data;
        let sum = 0; for (let i = 0; i < d.length; i += 4) sum += d[i] + d[i + 1] + d[i + 2];
        return {w: c.width, sum: sum};
    }""")
    assert px["w"] > 1 and px["sum"] > 0, px
    expect(page.locator('canvas[data-preview="7"]')).to_have_count(0)


def fleet_rig():
    # Three boxes that see each other through the hub's mDNS shim.
    rack_b, rack_c = Device("--mac", "30eda0000002"), Device("--mac", "30eda0000003")
    rack_b.post("/api/global", {"short_name": "Rack B"})
    rack_c.post("/api/global", {"short_name": "Rack C"})
    rack_a = Device("--mac", "30eda0000001",
                    "--peer", f"Rack B,{rack_b.port},30eda0000002,0",
                    "--peer", f"Rack C,{rack_c.port},30eda0000003,0")
    rack_a.post("/api/global", {"short_name": "Rack A"})
    return rack_a, rack_b, rack_c


def test_several_boxes_get_tabs_at_the_top_and_no_master(browser):
    rack_a, rack_b, rack_c = fleet_rig()
    ctx = browser.new_context(viewport={"width": 1440, "height": 900})
    try:
        pg = ctx.new_page()
        pg.goto(f"http://pixfrog.local:{rack_a.port}/")
        tabs = pg.locator("#pf-fleet [data-tab]")
        expect(tabs).to_have_text(["All pixfrogs", "Rack A", "Rack B", "Rack C"])
        # The bar is the first thing on the page, above any box UI.
        assert pg.evaluate("document.body.firstElementChild.id") == "pf-fleet"
        # pixfrog.local opens on the overview: one card per box, none singled out.
        cards = pg.locator("#pf-hub .hub-card")
        expect(cards).to_have_count(3)
        expect(pg.locator("#pf-app")).to_be_hidden()
        expect(cards.nth(1)).to_contain_text("pixfrog-0002.local")
        expect(cards.nth(1)).to_contain_text("fps")  # its live status arrived
        assert "this device" not in pg.locator("body").inner_text()
        expect(pg.locator("#pf-hub .hub-tag")).to_have_count(0)

        # A sibling: its own UI full page under the bar, the only sidebar shown.
        cards.nth(2).click()
        expect(tabs.nth(3)).to_have_class(re.compile(r"\bon\b"))
        ifr = pg.locator("#pf-iframe")
        expect(ifr).to_be_visible()
        assert str(rack_c.port) in ifr.get_attribute("src")
        expect(pg.locator("#pf-app")).to_be_hidden()
        expect(pg.locator("#pf-hub")).to_be_hidden()
        child = pg.frame_locator("#pf-iframe")
        expect(child.locator("aside")).to_be_visible()
        expect(child.locator("#pf-fleet")).to_have_count(0)  # no nested tab bar

        # The box that served the page is a tab like the others.
        tabs.nth(1).click()
        expect(pg.locator("#pf-app")).to_be_visible()
        expect(ifr).to_be_hidden()
        expect(pg.locator("[data-screen-title]")).to_have_text("Dashboard")
        pg.locator('div[data-nav="scenes"]').click()
        expect(tabs.nth(1)).to_have_class(re.compile(r"\bon\b"))  # the sidebar stays in its box

        # A sibling that stops answering is shown offline, not dropped.
        rack_c.close()
        tabs.nth(0).click()
        expect(cards.nth(2)).to_have_class(re.compile(r"\boff\b"), timeout=8000)

        # Opened by its own address (not pixfrog.local), a box starts on its tab.
        pg.goto(f"http://127.0.0.1:{rack_a.port}/")
        expect(tabs.first).to_be_visible()
        expect(pg.locator("#pf-fleet .pf-tab.on")).to_have_text("Rack A")
        expect(pg.locator("#pf-app")).to_be_visible()
    finally:
        ctx.close()
        rack_a.close()
        rack_b.close()
        try:
            rack_c.close()
        except Exception:
            pass


@pytest.fixture
def boxes(browser):
    """Rack A and Rack B, the same rig, each knowing of the other, with Art-Net
    between them (api_host.cpp); and Rack A's page on its Live screen."""
    pa, pb = free_ports(2)
    a = Device("--demo", "--mac", "30eda0000001", "--peer", f"Rack B,{pb},30eda0000002,0", port=pa)
    b = Device("--demo", "--mac", "30eda0000002", "--peer", f"Rack A,{pa},30eda0000001,0", port=pb)
    for d, name in ((a, "Rack A"), (b, "Rack B")):
        d.post("/api/global", {"short_name": name, "scene_fade_ms": 0})
        d.post("/api/show", {"scene": None})
    ctx = browser.new_context(viewport={"width": 1440, "height": 900})
    ctx.set_default_timeout(8000)
    errors = []
    ctx.on("weberror", lambda e: errors.append(str(e.error)))
    pg = ctx.new_page()
    pg.goto(a.url + "/")
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    yield pg, a, b
    ctx.close()
    a.close()
    b.close()
    assert not errors, f"JavaScript errors: {errors}"


def plan(pg, name):
    """The stage of a box on the Live screen."""
    return pg.locator("#lv-stages .lv-plan").filter(has=pg.locator(f'.lv-nm:text-is("{name}")'))


def along(pg, b):
    b.post("/api/global", {"follow_live": True})
    pg.locator(".lv-plan-h button", has_text="Rack B").click()
    expect(plan(pg, "Rack B")).to_have_count(1)
    expect(plan(pg, "Rack B").locator(".lv-note")).to_have_count(0)


def test_a_box_goes_along_once_it_is_allowed_to(boxes):
    pg, a, b = boxes
    act(pg, "scene:2").click()
    playing(a, {-1: 2})
    # Its stage comes beside this one's, and says that it does not follow.
    expect(pg.locator("#lv-stages .lv-plan")).to_have_count(1)
    pg.locator(".lv-plan-h button", has_text="Rack B").click()
    there = plan(pg, "Rack B")
    expect(there.locator(".lv-plan-s")).to_contain_text("Not following yet")
    act(pg, "palette:2").click()
    asked(a, {"palette": 2})
    time.sleep(0.3)
    showing(b, rows=[])

    # Allowed on its own Network screen, a tab away; then it joins what plays.
    there.locator("[data-lv-rig^=net]").click()
    child = pg.frame_locator("#pf-iframe")
    expect(child.locator("[data-screen-title]")).to_have_text("Network")
    child.locator("label", has=pg.locator("#a-follow")).locator(".sw").click()
    child.locator('[data-action="save"]').click()
    until(lambda: b.get("/api/config")["global"]["follow_live"], "it follows")
    pg.locator("#pf-fleet [data-tab]").nth(1).click()
    colors = a.get("/api/config")["palettes"][2]["colors"]
    playing(b, {-1: 2})
    asked(b, {"colors": colors})
    expect(there.locator(".lv-plan-s")).to_be_empty()

    # What is done here is done there: a scene by its name, a palette by its
    # colours, the levels, the time, a pad let go of, a trigger held down.
    act(pg, "scene:4").click()
    playing(b, {-1: 4})
    act(pg, "effect:3").click()
    asked(b, lambda s: s.get("effect") == 3)
    type_in(lv(pg, "level@all")[1], "40")
    b.post("/api/show", {"bpm": 90})
    act(pg, "dark@all").first.click()
    showing(b, blackout=True, grand=40)
    act(pg, "dark@all").first.click()
    act(pg, "clear").click()
    showing(b, blackout=False)
    asked(b, {})
    playing(b, {-1: 4})
    black = [g["name"] for g in a.get("/api/config")["triggers"]].index("Black")
    act(pg, f"trigger:{black}").scroll_into_view_if_needed()
    act(pg, f"trigger:{black}").hover()
    pg.mouse.down()
    showing(b, triggers=1 << black)
    pg.mouse.up()
    showing(b, triggers=0)
    act(pg, "scene:4").click()
    playing(b, {})

    # A page that opens touches nothing; it goes on where it was.
    b.post("/api/show", {"scene": 3})
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    expect(plan(pg, "Rack B")).to_have_count(1)
    time.sleep(1)
    playing(b, {-1: 3})
    act(pg, "scene:1").click()
    playing(b, {-1: 1})
    # No longer along, it stays as it is.
    plan(pg, "Rack B").locator("[data-lv-rig^=drop]").click()
    expect(pg.locator("#lv-stages .lv-plan")).to_have_count(1)
    act(pg, "scene:2").click()
    playing(a, {-1: 2})
    time.sleep(0.3)
    playing(b, {-1: 1})


def test_a_look_is_turned_on_the_stage_of_another_box(boxes):
    pg, a, b = boxes
    b.post("/api/groups", {"groups": [{"name": "Truss", "members": [[0, 0], [0, 1], [0, 2]]}]})
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    full(pg)
    act(pg, "scene:1").click()
    along(pg, b)
    playing(b, {-1: 1})
    act(pg, "across:sweep").click()
    asked(b, {"across": "sweep"})
    # The arrow is on one stage, the one of what is picked: here, everything.
    there = "#lv-stages .lv-plan:nth-child(2) canvas"
    assert pg.locator(there).count() == 1 and arrow(pg, there) is None
    pull(pg, "#lv-stage", 0, 50)
    for box in (a, b):
        asked(box, {"across": "sweep", "turn": 90})
    # A group of that box alone has its row here: its stage has the arrow.
    expect(act(pg, "pick@r0").first).to_have_text("Truss")
    act(pg, "pick@r0").first.click()
    act(pg, "effect:1").click()
    act(pg, "across:sweep").click()
    asked(b, {"effect": 1, "across": "sweep"}, group=0)
    until(lambda: arrow(pg, there, flat=True), "its arrow is there, and no more the one of everything")
    pull(pg, there, 0, 50)
    asked(b, {"effect": 1, "across": "sweep", "turn": 90}, group=0)
    playing(a, {-1: 1})
    asked(a, {"across": "sweep", "turn": 90})


def test_a_box_that_joins_takes_what_the_groups_show(boxes):
    pg, a, b = boxes
    a.post("/api/groups", {"groups": [{"name": "Bars", "members": [[0, 0]]}, {"name": "Floor", "members": [[6, 0]]},
                                      {"name": "Truss", "members": [[4, 0]]}]})
    b.post("/api/groups", {"groups": [{"name": "Truss", "members": [[4, 0]]}, {"name": "BARS", "members": [[1, 1]]}]})
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    # A look of the hand's on the bars, a scene on the floor, the truss dark, a
    # layer over it all: each on its group there, where it has one of that name.
    a.post("/api/show", {"scene": 3, "set": {"palette": 1}})
    a.post("/api/show", {"groups": [0], "set": {"palette": 2, "effect": 4}, "master": 50})
    a.post("/api/show", {"groups": [2], "blackout": True})
    a.post("/api/show", {"groups": [1], "scene": 2})
    a.post("/api/show", {"all": True, "layer": 2, "set": {"effect": 6}, "blend": "add", "level": 30})
    expect(act(pg, "scene:2").locator(".pad-s")).to_have_text("Floor")  # the page knows of it all
    colors = [p["colors"] for p in a.get("/api/config")["palettes"]]
    along(pg, b)
    playing(b, {-1: 3, 1: -2})
    showing(b, group_blackout=1, group_master=[100, 50], blackout=False, layers=lambda v: v[2] == {"blend": "add", "level": 30})
    asked(b, {"colors": colors[1]})
    asked(b, {"colors": colors[2], "effect": 4}, group=1)
    asked(b, {"effect": 6}, layer=2)


def test_boxes_that_go_along_are_in_step(boxes):
    pg, a, b = boxes
    full(pg)
    act(pg, "scene:2").click()
    along(pg, b)
    playing(b, {-1: 2})
    # Both stop at the same place of the same rainbow, but for the time the word
    # takes to get there: next to nothing at a slow tempo.
    type_in(lv(pg, "bpm")[1], "12")
    showing(b, bpm=12)
    act(pg, "freeze").click()
    showing(b, freeze=True)
    type_in(lv(pg, "fade")[1], "1")
    showing(b, fade_ms=1000)
    same = """() => { const px = [...document.querySelectorAll('.lv-stage')].map(c => c.getContext('2d').getImageData(0, 0, c.width, c.height));
        if (px.length < 2 || px[0].width !== px[1].width) return 'not drawn';
        let lit = 0, off = 0; px[0].data.forEach((v, i) => { if (v > 60) lit++; if (Math.abs(v - px[1].data[i]) > 24) off++; });
        return lit < 1000 ? 'dark' : off; }"""
    until(lambda: pg.evaluate(same) == 0, "the two stages are alike")
    # A trigger there too, and only while it is held.
    lit = lambda: sum(light(pg, "#lv-stages .lv-plan:nth-child(2) canvas"))
    before = lit()
    blinder = [g["name"] for g in a.get("/api/config")["triggers"]].index("Blinder")
    act(pg, f"trigger:{blinder}").scroll_into_view_if_needed()
    act(pg, f"trigger:{blinder}").hover()
    pg.mouse.down()
    until(lambda: lit() > 1.3 * before, "all of it lit")
    pg.mouse.up()
    until(lambda: abs(lit() - before) < before / 50, "as it was")


def test_a_box_goes_on_when_the_search_misses_it(boxes):
    pg, a, b = boxes
    pg.clock.install()  # the list is asked for every two seconds
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    along(pg, b)
    # Its answer gets lost, then the whole list: it still answers, so it stays.
    me = [d for d in a.get("/api/peers") if d["self"]]
    for scene, answer in ((1, lambda r: r.fulfill(json=me)), (2, lambda r: r.abort())):
        pg.route("**/api/peers", answer)
        with pg.expect_request("**/api/peers"):
            pg.clock.fast_forward(10000)
        act(pg, f"scene:{scene}").click()
        showing(b, rows=lambda v: [r["scene"] for r in v] == [scene])
        pg.unroute("**/api/peers")
    # Off, it goes.
    pg.route("**/api/peers", lambda r: r.fulfill(json=me))
    b.close()
    for _ in range(2):  # it does not answer; it is not in the list
        pg.clock.fast_forward(10000)
        pg.wait_for_timeout(200)
    expect(pg.locator("#pf-fleet")).to_be_hidden()
    expect(pg.locator("#lv-stages .lv-plan")).to_have_count(1)


def test_the_hand_on_another_stage(boxes):
    pg, a, b = boxes
    b.post("/api/groups", {"groups": [{"name": "Bars", "members": [[0, 0]]}, {"name": "Truss", "members": [[4, 0]]}]})
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    act(pg, "scene:2").click()
    along(pg, b)
    playing(b, {-1: 2})
    # A strip of the other stage picks its group, that this box has not: the pads
    # act there alone, and show that place.
    there = plan(pg, "Rack B").locator("canvas")
    box = there.bounding_box()
    lit = lambda: pg.evaluate("""c => { const w = document.querySelector('#lv-stages .lv-plan:nth-child(2) canvas'), d = w.getContext('2d').getImageData(0, 0, w.width, w.height).data;
        for (let i = 0; i < d.length; i += 4) if (Math.max(d[i], d[i + 1], d[i + 2]) > 200) return [i / 4 % w.width / w.width, Math.floor(i / 4 / w.width) / w.height]; }""")
    until(lit, "it is lit")
    x, y = lit()  # its topmost strip: output 5
    there.click(position={"x": x * box["width"] + 2, "y": y * box["height"] + 1})
    far = pg.locator('#lv .mx-n.on').first
    expect(far).to_have_text("Truss")
    act(pg, "effect:1").click()
    asked(b, {"effect": 1}, group=1)
    playing(b, {-1: 2, 1: -2})
    playing(a, {-1: 2})
    expect(act(pg, "palette:own@r0")).to_have_class(LIT)
    act(pg, "palette:3").click()
    expect(act(pg, "palette:3@r0")).to_have_class(LIT)
    asked(b, lambda s: "colors" in s, group=1)
    act(pg, "palette:3@r0").click()
    asked(b, {"effect": 1}, group=1)
    showing(a, rows=lambda rows: [r["set"] for r in rows] == [{}])
    # A group of a name on both boxes is one row.
    expect(act(pg, "pick@g0").first).to_have_text("Bars")
    act(pg, "effect:4@g0").click()
    asked(a, {"effect": 4}, group=0)
    asked(b, {"effect": 4}, group=0)


def within(*devices):
    """What each has been told of a larger stage than its own rig."""
    return [d.get("/api/status")["show"].get("within") for d in devices]


def one_stage(pg):
    """The rig of Rack B hangs on the stage of Rack A, or on its own again."""
    pg.locator('#lv-stages [data-lv-rig^="one:"]').click()


def hangs(pg):
    """Where it hangs there: [x, y, whether it does]."""
    return pg.evaluate("JSON.parse(localStorage.getItem('pf-stage'))['30eda0000002']")


def pull_rig(pg, dx, dy, let_go=True):
    """Pulls it by its name: the middle of what is filled behind it."""
    find = """c => { const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data, x = [], y = [];
        for (let i = 0; i < d.length; i += 4) if (d[i] === 18 && d[i + 1] === 20 && d[i + 2] === 18) { x.push(i / 4 % c.width); y.push(Math.floor(i / 4 / c.width)); }
        if (x.length < 500) return null;
        const r = c.getBoundingClientRect(), mid = v => v.sort((p, q) => p - q)[v.length >> 1];
        return [r.left + mid(x) * r.width / c.width, r.top + mid(y) * r.height / c.height]; }"""
    cv = pg.locator("#lv-stage")
    until(lambda: cv.evaluate(find), "the name is there to pull")
    at = cv.evaluate(find)
    pg.mouse.move(*at)
    pg.mouse.down()
    pg.mouse.move(at[0] + dx, at[1] + dy, steps=6)
    if let_go:
        pg.mouse.up()


def test_a_look_goes_from_the_rig_of_a_box_to_the_next(boxes):
    """On one stage, two boxes show what one with the two rigs would."""
    pg, a, b = boxes
    for d in (a, b):
        small_stage(d)
        d.post("/api/fseq/stop", {})
        d.post("/api/effect/0", {"name": "Still", "generator": 2, "colors": ["#ff2200"], "speed": 0, "param": 0})
        d.post("/api/scene/0", {"name": "Across", "parts": [{"effect": 0, "palette": -1, "across": "sweep", "turn": 20}]})
    pg.reload()
    nav(pg, "live")
    along(pg, b)
    here, there = a.get("/api/config"), b.get("/api/config")
    pg.evaluate("""async at => { window.e = window.pfEngine(); await e.load(); window.sent = [];
        for (const [i, url] of at.entries()) { const w = new WebSocket(url.replace('http', 'ws') + '/api/ws'); w.binaryType = 'arraybuffer';
          w.onmessage = m => { if (m.data instanceof ArrayBuffer && new Uint8Array(m.data)[0] === 76) sent[i] = [...new Uint8Array(m.data)]; };
          await new Promise(ok => w.onopen = ok); w.send('leds 1'); } }""", [a.url, b.url])

    def outs(frame):
        at, out = 2, []
        for _ in range(frame[1]):
            n = frame[at + 2] | frame[at + 3] << 8
            out.append(frame[at + 4:at + 4 + 3 * n])
            at += 4 + 3 * n
        return out

    def shown():
        sent = pg.evaluate("[sent[0], sent[1]]")
        return [outs(f)[:3] for f in sent] if all(sent) else []

    def drawn(**part):
        """One box with both, as they hang: the rig of Rack B on its outputs 4 to 6."""
        x = hangs(pg)
        plan = here["stage"] + [[it[0] + 3] + it[1:4] + [v + x[k % 2] for k, v in enumerate(it[4:])] for it in there["stage"]]
        frame = pg.evaluate("""([channels, plan, fx, part]) => { e.rig(channels, []); e.stage(plan); e.effect(fx); e.stop();
            e.layer(0); e.play(0, 0, 0, 'each', false, 1, part);
            return [...e.frame(0, 512)]; }""", [here["channels"][:3] + there["channels"][:3] + here["channels"][6:], plan, here["effects"][0], part])
        return [outs(frame)[:3], outs(frame)[3:6]]

    def same(want):
        got = shown()
        return len(got) == len(want) and all(
            len(x) == len(y) and max(abs(p - q) for p, q in zip(x, y)) <= 2
            for g, w in zip(got, want) for x, y in zip(g, w))

    act(pg, "scene:0").click()
    until(lambda: len(shown()) == 2 and max(shown()[0][0]) > 100 and shown()[0] == shown()[1], "each on its own rig")
    assert within(a, b) == [None, None]
    expect(pg.locator("#lv-stages .lv-plan")).to_have_count(2)

    one_stage(pg)
    expect(pg.locator("#lv-stages .lv-plan")).to_have_count(1)
    until(lambda: same(drawn(across="sweep", turn=20)), "one sweep over both")
    assert shown()[0] != shown()[1]
    assert hangs(pg) == [66, 0, 1]  # beside this one's, that is 60 wide

    # Pulled elsewhere: the look goes with it, before it is let go.
    pull_rig(pg, -60, 25, let_go=False)
    until(lambda: hangs(pg)[0] < 60 and hangs(pg)[1] > 0 and same(drawn(across="sweep", turn=20)), "it follows the rig")
    pg.mouse.up()
    # What is asked for next, too. Its point is a share of the two.
    pg.locator('[data-lv-page="full"]').click()
    act(pg, "across:circles").click()
    until(lambda: same(drawn(across="circles", x=128, y=128)), "circles from the middle of both")
    type_in(lv(pg, "x")[1], "100")
    until(lambda: same(drawn(across="circles", x=255, y=128)), "from the right end of Rack B")

    # Its own stage again: each on its own rig.
    one_stage(pg)
    until(lambda: within(a, b) == [None, None] and shown()[0] == shown()[1], "each on its own again")


def test_one_stage_for_two_boxes_is_kept(boxes):
    pg, a, b = boxes
    for d in (a, b):
        small_stage(d)
    pg.reload()
    nav(pg, "live")
    along(pg, b)
    one_stage(pg)
    until(lambda: None not in within(a, b), "both know of it")
    # Near the line of the other's, it is on it; with Alt it is where the hand is.
    pull_rig(pg, 40, 6)
    x, y, on = hangs(pg)
    assert x > 66 and [y, on] == [0, 1]
    pg.keyboard.down("Alt")
    pull_rig(pg, 0, 6)
    pg.keyboard.up("Alt")
    until(lambda: within(a, b)[1] and within(a, b)[1][1::2] == [v - hangs(pg)[1] for v in within(a, b)[0][1::2]], "the same corners")
    x, y, _ = hangs(pg)
    ours, theirs = within(a, b)
    assert 0 < y < 6 and theirs[::2] == [v - x for v in ours[::2]]

    # A scene started without a word of it is on that rig alone; opening the page
    # changes nothing of what plays, and the next pad is on them both again.
    a.post("/api/show", {"scene": 2})
    assert within(a, b) == [None, theirs]
    pg.reload()
    nav(pg, "live")
    expect(pg.locator("#lv-stages .lv-plan")).to_have_count(1)
    expect(plan(pg, "Rack B").locator('[data-lv-rig^="one:"]')).to_have_class(LIT)
    pg.wait_for_timeout(1500)
    assert within(a, b) == [None, theirs]
    act(pg, "scene:1").click()
    until(lambda: within(a, b) == [ours, theirs], "a pad says how far it goes")

    # In a window of its own the stage is the same one.
    alone = pg.context.new_page()
    alone.goto(a.url + "/?view=stage")
    expect(alone.locator("#pf-full .lv-plan-h")).to_have_text("Rack A+ Rack B")
    expect(alone.locator("#pf-full canvas")).to_have_count(1)

    # A box that no longer goes along has its rig to itself, and so has this one.
    plan(pg, "Rack B").locator("[data-lv-rig^=drop]").click()
    until(lambda: within(a, b) == [None, None], "nothing of it is left")
    expect(alone.locator("#pf-full .lv-plan-h")).to_have_text("Rack A")
    along(pg, b)
    until(lambda: within(a, b) == [ours, theirs], "back where it was")

    # It begins to follow: what plays on this rig alone goes over them both.
    b.post("/api/global", {"follow_live": False})
    a.post("/api/show", {"scene": 2})
    pg.reload()
    nav(pg, "live")
    expect(plan(pg, "Rack B").locator(".lv-note")).to_have_text("Not following yet")
    assert within(a) == [None]
    b.post("/api/global", {"follow_live": True})
    playing(b, {-1: 2})
    until(lambda: within(a, b) == [ours, theirs], "this one is told, too")


def switched_on(b, a):
    """Rack B with its power back: it has forgotten what it played."""
    b.proc = Device("--demo", "--mac", "30eda0000002", "--peer", f"Rack A,{a.port},30eda0000001,0", port=b.port).proc
    b.post("/api/global", {"follow_live": True, "scene_fade_ms": 0})
    b.post("/api/show", {"scene": None})


def test_a_box_without_power_keeps_its_place(boxes):
    """What the others play goes on as it was."""
    pg, a, b = boxes
    for d in (a, b):
        small_stage(d)
    pg.clock.install()  # the list is asked for every two seconds
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    along(pg, b)
    one_stage(pg)
    act(pg, "scene:2").click()
    playing(b, {-1: 2})
    until(lambda: None not in within(a, b), "on one stage")
    ours, theirs = within(a, b)

    def off():
        me = [d for d in a.get("/api/peers") if d["self"]]
        pg.route("**/api/peers", lambda r: r.fulfill(json=me))
        b.close()
        for _ in range(2):
            pg.clock.fast_forward(10000)
            pg.wait_for_timeout(200)
        expect(pg.locator("#pf-fleet")).to_be_hidden()
        expect(plan(pg, "Rack B").locator(".lv-note")).to_have_text("offline")

    off()
    assert within(a) == [ours]
    act(pg, "scene:1").click()
    playing(a, {-1: 1})
    assert within(a) == [ours]

    switched_on(b, a)
    small_stage(b)
    pg.unroute("**/api/peers")
    pg.clock.fast_forward(10000)
    playing(b, {-1: 1})
    until(lambda: within(a, b) == [ours, theirs], "it is told of the stage again")
    expect(plan(pg, "Rack B").locator(".lv-note")).to_have_count(0)

    # It can be taken off the stage while it is not there.
    off()
    plan(pg, "Rack B").locator("[data-lv-rig^=drop]").click()
    until(lambda: within(a) == [None], "this rig alone")
    expect(pg.locator("#lv-stages .lv-plan-h")).to_be_empty()


def test_a_box_switched_on_during_the_show_goes_along(boxes):
    pg, a, b = boxes
    along(pg, b)
    b.close()
    pg.clock.install()
    pg.reload()
    nav(pg, "live")
    act(pg, "scene:2").click()
    playing(a, {-1: 2})
    switched_on(b, a)
    playing(b, {})
    pg.clock.fast_forward(60000)  # the page was open long before
    playing(b, {-1: 2})


def test_the_hand_on_a_rig_of_one_stage(boxes):
    pg, a, b = boxes
    for d in (a, b):
        small_stage(d)
        d.post("/api/fseq/stop", {})
    b.post("/api/groups", {"groups": [{"name": "Its bars", "members": [[0, k] for k in range(4)]}]})
    pg.reload()
    nav(pg, "live")
    along(pg, b)
    one_stage(pg)
    expect(act(pg, "pick@r0").first).to_have_text("Its bars")
    act(pg, "effect:-1@r0").click()
    act(pg, "palette:0@r0").click()  # red, the only light there is
    playing(b, {0: -2})
    playing(a, {})
    expect(act(pg, "pick@all").first).to_have_class(LIT)
    # A bar of that rig: its group there.
    cv = pg.locator("#lv-stage")
    top = """c => { const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
        for (let i = 0; i < d.length; i += 4) if (d[i] > 200 && d[i + 1] < 60) return [i / 4 % c.width * c.clientWidth / c.width, Math.floor(i / 4 / c.width) * c.clientHeight / c.height]; }"""
    until(lambda: cv.evaluate(top), "it is lit")
    x, y = cv.evaluate(top)
    cv.click(position={"x": x + 1, "y": y + 1})
    expect(act(pg, "pick@r0").first).to_have_class(LIT)
    act(pg, "effect:1").click()
    asked(b, lambda s: s.get("effect") == 1, group=0)
    playing(a, {})


def test_a_box_that_lacks_a_scene_takes_the_show(boxes):
    pg, a, b = boxes
    a.post("/api/scenes/add", {"name": "Encore", "parts": [{"group": 0, "effect": 1}, {"group": 1, "effect": 2}]})
    a.post("/api/groups", {"groups": [{"name": "Bars", "members": [[0, 0]]}, {"name": "Floor", "members": [[6, 0]]}]})
    b.post("/api/scenes/move", {"from": 0, "to": 3})
    b.post("/api/groups", {"groups": [{"name": "Truss", "members": [[4, 0]]}, {"name": "bars", "members": [[1, 1]]}]})
    pg.reload()
    expect(pg.locator("#pf-fleet [data-tab]")).to_have_count(3)
    nav(pg, "live")
    along_b = pg.locator(".lv-plan-h button", has_text="Rack B")
    b.post("/api/global", {"follow_live": True})
    along_b.click()
    # The scene of a name, wherever it is in the list there.
    act(pg, "scene:0").click()
    playing(b, {-1: 3})
    last = len(a.get("/api/config")["scenes"]) - 1
    expect(act(pg, f"scene:{last}")).to_have_class(re.compile(r"\bmiss\b"))
    expect(act(pg, f"scene:{last}")).to_have_attribute("title", re.compile("Rack B"))
    expect(act(pg, "scene:0")).not_to_have_class(re.compile(r"\bmiss\b"))
    there = plan(pg, "Rack B")
    expect(there.locator(".lv-plan-s")).to_contain_text("1 scene missing")

    there.locator("[data-lv-rig^=show]").click()
    child = pg.frame_locator("#pf-iframe")
    expect(child.locator("[data-modal-title]")).to_contain_text("Rack A")
    child.locator("[data-modal-confirm]").click()
    until(lambda: len(b.get("/api/config")["scenes"]) == last + 1, "it has them all")
    want, got = a.get("/api/config"), b.get("/api/config")
    assert [s["name"] for s in got["scenes"]] == [s["name"] for s in want["scenes"]]
    # Its groups are its own: the one of that name, and a new one to fill.
    until(lambda: len(b.get("/api/config")["groups"]) == 3, "its groups")
    assert b.get("/api/config")["groups"] == [{"name": "Truss", "members": [[4, 0]]},
                                              {"name": "bars", "members": [[1, 1]]}, {"name": "Floor", "members": []}]
    assert [p["group"] for p in b.get("/api/config")["scenes"][last]["parts"]] == [1, 2]
    pg.locator("#pf-fleet [data-tab]").nth(1).click()
    expect(there.locator(".lv-plan-s")).to_be_empty(timeout=15000)


def test_a_lone_box_on_pixfrog_local_is_its_usual_ui(page, device):
    page.goto(device.url.replace("127.0.0.1", "pixfrog.local") + "/")
    expect(page.locator("[data-screen-title]")).to_have_text("Dashboard")
    expect(page.locator("#pf-hub")).to_be_hidden()
    expect(page.locator("#pf-fleet")).to_be_hidden()  # one box: no tabs
    expect(page.locator('[data-live="mdns-host"]').first).to_have_text("pixfrog-3456.local")


@pytest.mark.device_args("--no-persist")
def test_a_dead_nvs_raises_the_not_saved_banner(page, device):
    expect(page.locator("#nv-banner")).to_be_visible()
    expect(page.locator("#nv-banner")).to_contain_text("not being saved")


def test_settings_that_persist_show_no_banner(page, device):
    expect(page.locator("#rb-banner")).to_be_hidden()
    page.wait_for_timeout(1500)  # a status has been applied
    expect(page.locator("#nv-banner")).to_be_hidden()


def test_icon_colours_reach_the_svg(page, device):
    # Lucide swaps each <i data-lucide> for an <svg>, keeping its class but not
    # its style: a colour must come from a class (or a parent), never style=.
    import gzip
    with urllib.request.urlopen(device.url + "/") as r:
        html = r.read()
    html = gzip.decompress(html).decode() if html[:2] == b"\x1f\x8b" else html.decode()
    assert not re.search(r"<i\b[^<>]*data-lucide[^<>]*style=", html)
    accent, warn = "rgb(63, 212, 99)", "rgb(232, 178, 58)"
    film = page.locator('[data-screen="dashboard"] svg.fg-warn').first  # NOW PLAYING
    assert film.evaluate("e => getComputedStyle(e).color") == warn
    nav(page, "channels")
    zap = page.locator('[data-action="identify-chan"] svg').first
    assert zap.evaluate("e => getComputedStyle(e).color") == accent


# ── The GitHub Pages demo (tools/demo): the SPA against a simulated box ───────

def test_the_demo_snapshot_covers_the_api():
    # mock.js starts from tools/demo/snapshot.json: a field the API gained
    # since is missing from the demo until the snapshot is refreshed.
    r = subprocess.run([sys.executable, os.path.join(FIRMWARE_DIR, "tools", "demo", "snapshot.py"), "--check"],
                       capture_output=True, text=True, env=dict(os.environ, PIXFROG_API_HOST=HOST_BIN))
    assert r.returncode == 0, r.stdout + r.stderr


def test_the_demo_runs_the_ui_on_a_simulated_box(browser, tmp_path):
    import functools
    import http.server
    import threading
    subprocess.run([sys.executable, os.path.join(FIRMWARE_DIR, "tools", "demo", "build.py"),
                    str(tmp_path / "demo")], check=True, capture_output=True)
    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(tmp_path))
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    ctx = browser.new_context(viewport={"width": 1440, "height": 900}, accept_downloads=True)
    errors = []
    try:
        pg = ctx.new_page()
        pg.on("pageerror", lambda e: errors.append(str(e)))
        pg.goto(f"http://127.0.0.1:{srv.server_port}/demo/")
        expect(pg.locator("#pf-demo-banner")).to_contain_text("simulated box")
        expect(pg.locator("[data-screen-title]")).to_have_text("Dashboard")
        expect(pg.locator('canvas[data-preview="0"]')).to_have_attribute("width", re.compile(r"[1-9]\d*"))
        for screen in ["live", "scenes", "effects", "palettes", "fseq", "channels", "stage", "groups", "profiles", "control",
                       "network", "system", "maint", "dashboard"]:
            nav(pg, screen)
            expect(pg.locator("[data-screen-title]")).not_to_have_text("")
        # It draws with the firmware's engine: its outputs on the stage plan.
        nav(pg, "stage")
        until(lambda: sum(light(pg, "#st-cv")) > 0, "the simulated outputs show")
        # Its show answers to the hand: a scene, a colour over it, both kept as a scene.
        nav(pg, "live")
        act(pg, "scene:1").click()
        expect(act(pg, "scene:1")).to_have_class(LIT)
        act(pg, "palette:3").click()
        expect(act(pg, "palette:3")).to_have_class(LIT)
        act(pg, "scene:1").click()
        expect(act(pg, "scene:1")).not_to_have_class(LIT)
        act(pg, "scene:2").click()
        expect(act(pg, "scene:2")).to_have_class(LIT)
        # A group of its own, a trigger that adds its light as long as it is held, a layer.
        act(pg, "effect:4@g0").click()
        expect(act(pg, "effect:4@g0")).to_have_class(LIT)
        expect(act(pg, "effect:4@g1")).not_to_have_class(LIT)
        pg.locator('[data-lv-page="full"]').click()
        act(pg, "layer:1").click()
        act(pg, "effect:-1@g3").click()
        expect(act(pg, "effect:-1@g3")).to_have_class(LIT)
        pg.locator('[data-lv-page="simple"]').click()
        before = sum(light(pg, "#lv-stage"))
        act(pg, "trigger:2").hover()  # Blinder
        pg.mouse.down()
        until(lambda: sum(light(pg, "#lv-stage")) > 1.2 * before, "the trigger lights it all")
        expect(act(pg, "trigger:2")).to_have_class(re.compile(r"\bheld\b"))
        pg.mouse.up()
        until(lambda: sum(light(pg, "#lv-stage")) < 1.1 * before, "and lets go")
        scenes = pg.locator('[data-lv-act^="scene:"]').count()
        act(pg, "store").click()
        pg.locator('[data-lv-act="store-ok"]').click()
        expect(pg.locator('[data-lv-act^="scene:"]')).to_have_count(scenes + 1)
        # The effect bank and the scenes' parts are editable on the simulated box.
        nav(pg, "effects")
        bank = pg.locator("[data-fx-row]").count()
        pg.locator('[data-action="fx-add"]').click()
        expect(pg.locator("[data-fx-row]")).to_have_count(bank + 1)
        nav(pg, "scenes")
        pg.locator('[data-pt-fx="0"]').select_option(str(bank))
        expect(pg.locator('[data-scene-row="0"]')).to_contain_text("New effect")
        pg.locator('[data-pt-colors="0"]').click()
        pg.locator("[data-pp-new]").click()  # a palette of its own
        pg.locator("[data-pp-back]").click()
        expect(pg.locator('[data-pp-pick="16"]')).to_have_class(re.compile(r"\bon\b"))
        pg.keyboard.press("Escape")
        pg.locator('[data-action="save"]').first.click()
        expect(pg.locator('[data-live="save-state"]').first).to_contain_text("saved")
        # A setting sticks in the page (the simulated box keeps it).
        nav(pg, "network")
        pg.fill("#n-host", "demo-rack")
        pg.locator('[data-action="save"]').first.click()
        expect(pg.locator('[data-live="node-name"]').first).to_have_text("demo-rack")
        # Identify runs every configured output; the backup downloads.
        nav(pg, "dashboard")
        pg.locator('[data-action="identify"]').first.click()
        expect(pg.locator('[data-live="save-state"]').first).to_contain_text("Identifying outputs")
        with pg.expect_download() as dl:
            pg.locator('[data-action="export"]').first.click()
        assert json.loads(open(dl.value.path()).read())["global"]["short_name"] == "demo-rack"
        # The simulated box keeps what was set across a reload, until told to
        # start over.
        pg.reload()
        expect(pg.locator('[data-live="node-name"]').first).to_have_text("demo-rack")
        nav(pg, "effects")
        expect(pg.locator("[data-fx-row]")).to_have_count(bank + 1)
        pg.on("dialog", lambda d: d.accept())
        pg.locator("#pf-demo-reset").click()
        expect(pg.locator('[data-live="node-name"]').first).not_to_have_text("demo-rack")
        # The patch sheet and a profile's DMX chart come out of the simulated box.
        nav(pg, "patch")
        with pg.expect_popup() as w:
            pg.locator('[data-screen="patch"] [data-action="doc"]').click()
        w.value.locator("#print").wait_for()
        assert w.value.locator("section").count() >= 5
        w.value.close()
        nav(pg, "profiles")
        with pg.expect_download() as dl:
            pg.locator("[data-pf-chart]").click()
        assert "Blue 0–100 %" in open(dl.value.path()).read()
        nav(pg, "effects")
        expect(pg.locator("[data-fx-row]")).to_have_count(bank)
    finally:
        ctx.close()
        srv.shutdown()
    assert not errors, errors


def test_the_document_of_the_configuration_and_the_dmx_charts(page, device):
    """What is printed for the show: every range with its address, the groups, the
    numbers of the scenes, the triggers, OSC when it is on, the API, and the DMX
    charts in annex — and a chart alone next to each OFL download."""
    device.post("/api/channel/0", {"protocol": "WS2815", "universe_start": 1,
                                   "dmx_start": 1, "fixtures": fixtures([1, 20], [21, 20, 0, 2], [41, 20, 0, 3]),
                                   "fixture_ctl": True, "fix_universe": 10, "fix_dmx_start": 101})
    device.post("/api/groups", {"groups": [{"name": "Top row", "members": [[0, 1], [0, 0]]}]})
    device.post("/api/control", {"enabled": True, "universe": 0, "address": 1})
    device.post("/api/midi", {"midi": ["note:0:36 trigger:0"]})
    page.reload()
    nav(page, "patch")

    def document():
        with page.expect_popup() as w:
            page.locator('[data-screen="patch"] [data-action="doc"]').click()
        w.value.locator("#print").wait_for()
        return w.value
    doc = document()
    text = doc.locator("body").inner_text()
    for needle in ("Control universe", "F2", "21–40", "RGB FX", "U10", "104", "WS2815 · 60 LED", "Profile 3", "Speed",
                   "8–15", "Shutter", "strobe 1Hz → 25Hz", "Master fine", "Top row", "1·F2 → 1·F1", "White strobe", "While held",
                   "N36", "/api/show", '{"groups":["Top row"]'):
        assert needle in text, needle
    parts = lambda d: d.locator("section").evaluate_all("l => l.map(s => s.id)")
    assert parts(doc) == ["patch", "groups", "lists", "triggers", "midi", "api", "charts"]  # OSC is off
    doc.locator('[data-part="charts"]').uncheck()
    expect(doc.locator("#charts")).to_be_hidden()
    doc.close()
    # With OSC, and without the pixels: the desk's sheet.
    device.post("/api/global", {"osc_enabled": True, "osc_port": 9001})
    page.locator("#sheet-pixels").uncheck()
    doc = document()
    assert "osc" in parts(doc)
    osc = doc.locator("#osc").inner_text()
    for needle in (":9001", "/pixfrog/trigger/White_strobe", "/pixfrog/group/Top_row/…"):
        assert needle in osc, needle
    assert "WS2815 · 60 LED" not in doc.locator("#patch").inner_text()
    doc.close()

    with page.expect_download() as dl:
        page.locator('[data-action="sheet-csv"]').click()
    csv = open(dl.value.path()).read().splitlines()
    assert csv[0] == "block,output,item,leds_from,leds_to,profile,universe,net,sub,uni,address,channels"
    assert csv[1].startswith("control,,DMX control,,,pixfrog control,0,0,0,0,1,")
    assert any(l.startswith("fixtures,1,F2,21,40,RGB FX,10,0,0,10,104,6") for l in csv), csv
    assert not any(l.startswith("pixels,") for l in csv)
    # A chart alone, from the profiles screen and the control universe.
    nav(page, "profiles")
    page.locator('[data-pf-row="2"]').click()
    with page.expect_download() as dl:
        page.locator("[data-pf-chart]").click()
    chart = open(dl.value.path()).read()
    assert dl.value.suggested_filename == "RGB-FX.chart.html"
    assert "DMX chart" in chart and "Speed" in chart and "10x the stored tempo" in chart
    assert "per effect of the bank" in chart and "Chase : speed" in chart and "Warm white : strobe" in chart
    assert "1–7" in chart and "Colour 1, steady" in chart
    nav(page, "control")
    with page.expect_download() as dl:
        page.locator("#ct-chart").click()
    chart = open(dl.value.path()).read()
    assert "Master" in chart and "fine: the low byte of" in chart and "Blackout" in chart


def test_effects_and_shows_travel_as_files(page, device, tmp_path):
    """An effect, the bank and a show (the looks without the hardware) leave as
    files built in the page and come back through the box's own API."""
    nav(page, "effects")
    n = page.locator("[data-fx-row]").count()
    page.locator('[data-fx-row="0"]').click()
    with page.expect_download() as dl:
        page.locator('[data-action="fx-export"]').click()
    one = json.loads(open(dl.value.path()).read())
    assert one["pixfrog"] == "effect" and one["effect"]["name"] == device.get("/api/config")["effects"][0]["name"]
    with page.expect_download() as dl:
        page.locator('[data-action="fx-export-all"]').click()
    bank = json.loads(open(dl.value.path()).read())
    assert bank["pixfrog"] == "effects" and len(bank["effects"]) == n
    # Import the one: added at the end, selected.
    one["effect"]["name"] = "From file"
    f = tmp_path / "x.effect.json"
    f.write_text(json.dumps(one))
    page.locator("#fx-file").set_input_files(str(f))
    expect(page.locator("[data-fx-row]")).to_have_count(n + 1)
    expect(page.locator(f'[data-fx-row="{n}"]')).to_contain_text("From file")
    assert device.get("/api/config")["effects"][n]["name"] == "From file"
    # A show file: the looks, nothing of the rig.
    nav(page, "maint")
    with page.expect_download() as dl:
        page.locator('[data-action="show-export"]').click()
    show = json.loads(open(dl.value.path()).read())
    assert show["pixfrog"] == "show" and len(show["effects"]) == n + 1
    assert "channels" not in show and "global" not in show
    assert set(show) >= {"effects", "palettes", "scenes", "groups", "profiles", "control"}
    # Imported on a box: the looks replaced, the rig untouched.
    show["effects"] = show["effects"][:2]
    show["effects"][0]["name"] = "Show look"
    before_rig = device.get("/api/config")["channels"]
    f = tmp_path / "x.show.json"
    f.write_text(json.dumps(show))
    page.on("dialog", lambda d: d.accept())
    page.locator("#show-file").set_input_files(str(f))
    expect(page.locator('[data-live="save-state"]')).to_contain_text("show imported")
    cfg = device.get("/api/config")
    assert [e["name"] for e in cfg["effects"]][:1] == ["Show look"] and len(cfg["effects"]) == 2
    assert cfg["channels"] == before_rig


def test_leaving_a_screen_with_unsaved_changes_asks_to_save_or_cancel(page, device):
    modal = page.locator("[data-modal-backdrop]")
    nav(page, "channels")
    page.locator("#cd-gam").fill("19")
    nav(page, "network")
    # A dialog over the dimmed page; the backdrop and Escape do not close it.
    expect(modal).to_be_visible()
    expect(modal).to_contain_text("Unsaved changes")
    expect(page.locator('[data-screen="channels"]')).to_be_visible()
    page.mouse.click(5, 5)
    page.keyboard.press("Escape")
    expect(modal).to_be_visible()
    # Cancel: the change is dropped and the move goes on.
    page.locator("[data-modal-cancel]").click()
    expect(modal).to_be_hidden()
    expect(page.locator('[data-screen="network"]')).to_be_visible()
    assert device.get("/api/config")["channels"][0]["gamma_x10"] != 19
    expect(page.locator('[data-live="save-state"]')).to_have_text("Changes dropped")
    # Save: the change reaches the box, then the move.
    nav(page, "channels")
    page.locator("#cd-gam").fill("20")
    page.locator('div[data-nav="system"]').click()
    expect(modal).to_be_visible()
    page.locator("[data-modal-confirm]").click()
    expect(page.locator('[data-screen="system"]')).to_be_visible()
    assert device.get("/api/config")["channels"][0]["gamma_x10"] == 20
    # Nothing pending: no dialog.
    nav(page, "network")
    expect(modal).to_be_hidden()
    expect(page.locator('[data-screen="network"]')).to_be_visible()


def test_leaving_the_page_with_unsaved_changes_asks_the_browser(page, device):
    seen = []
    page.on("dialog", lambda d: (seen.append(d.type), d.dismiss()))
    nav(page, "channels")
    page.locator("#cd-gam").click()  # a real gesture: the browser asks only after one
    page.keyboard.press("End")
    page.keyboard.type("1")
    expect(page.locator('[data-live="save-state"]')).to_contain_text("pending")
    # Leaving (here a navigation): the browser's own "leave site?"; declined, the page stays.
    with pytest.raises(Exception):
        page.goto("about:blank", timeout=3000)
    assert seen == ["beforeunload"]
    assert page.url.startswith(device.url)
    # Saved: the page leaves without a word.
    save(page)
    page.goto("about:blank")
    assert seen == ["beforeunload"]


def test_an_rgbw_strip_takes_every_order_with_w_first_or_last(page, device):
    device.post("/api/channel/0", {"protocol": "SK6812"})
    page.reload()
    nav(page, "channels")
    opts = page.locator("#cd-order option").all_inner_texts()
    assert len(opts) == 12 and opts[0] == "RGBW" and "WRGB" in opts and "WBGR" in opts
    assert all(o[0] == "W" or o[-1] == "W" for o in opts)
    page.locator("#cd-order").select_option("WRGB")
    save(page)
    assert device.get("/api/config")["channels"][0]["color_order"] == "WRGB"
    device.post("/api/channel/0", {"protocol": "WS2815", "color_order": "GRB"})
    page.reload()
    nav(page, "channels")
    assert len(page.locator("#cd-order option").all_inner_texts()) == 6  # RGB strip: the RGB six


def test_the_white_led_of_an_rgbw_output(page, device):
    nav(page, "channels")
    expect(cell(page, "all", "white")).to_have_count(0)  # an RGB strip has none
    device.post("/api/channel/0", {"protocol": "SK6812"})
    page.reload()
    nav(page, "channels")
    expect(cell(page, "all", "white")).to_have_value("substitute")  # the default
    cell(page, "F1", "white").select_option("add")
    save(page)
    assert device.get("/api/config")["channels"][0]["fixtures"][0]["white"] == "add"
