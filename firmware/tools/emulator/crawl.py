#!/usr/bin/env python3
"""Menu crawler for the headless emulator: visits every node, activates every
row, commits value edits and cancels the other editors, and checks that each
menu node and edit screen was reached. Selected screens are compared pixel for
pixel with golden images (tools/emulator/golden/<panel>/).

    tools/emulator/crawl.py [build/pixfrog_emu] [--panel nv3007|st7789]
    tools/emulator/crawl.py ... --update-golden     # after an intended UI change
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

# Every NodeId (menu_debug_state names) plus the editor kinds must be reached.
REQUIRED = {
    "MainMenu", "ShowMenu", "LooksMenu", "RigMenu", "DmxMenu", "BoxMenu",
    "NetworkMenu", "SettingsMenu", "ChannelMenu", "ScenesMenu", "FSeqMenu", "TestPatternMenu",
    "GapsMenu", "Stats", "About", "EditValue", "EditString", "EditIp", "EditUni", "ControlMenu",
    "ControlSlotMenu", "FixturesMenu", "FixtureMenu", "SceneListMenu", "SceneEditMenu",
    "ScenePartMenu", "PartOutputsMenu", "PatchListMenu", "OutputPatchMenu",
}
TFT_ONLY = set()

# Golden screens: path of (cursor) clicks from HOME, taken on the seeded state
# before the crawl edits anything. Only static screens — nothing that shows uptime or live counters.
GOLDEN = {
    "main_menu": [0],
    "show_menu": [0, 0],
    "rig_menu": [0, 1],
    "channel1": [0, 1, 0],
    "channel1_fixtures": [0, 1, 0, 1],
    "channel1_all_fixtures": [0, 1, 0, 1, 0],
    "channel1_fixture2": [0, 1, 0, 1, 2],
    "channel1_dead_px": [0, 1, 0, 2],
    "scenes_menu": [0, 0, 0],
    "scene_edit": [0, 2, 0, 1],
    "scene_part": [0, 2, 0, 1, 1],
    "dmx_menu": [0, 3],
    "patch_list": [0, 3, 0],
    "output_patch1": [0, 3, 0, 0],
    "output_patch2": [0, 3, 0, 1],  # pixels and fixtures at once
    "control_menu": [0, 3, 1],
}

SEED = [
    "set chan 0 1 1 300",    # WS2815
    "set chan 1 2 3 150",    # WS2812B
    "set chan 2 4 5 60",     # SK6812 (RGBW)
    "set chan 3 6 9 144",    # APA102 (clocked → Clock row)
    "set chan 4 8 11 64",    # LPD8806
    "set chan 5 7 13 100",   # SK9822
    "set chan 6 5 15 80",    # WS2814
    "set chan 7 0 17 10",    # Off
    "set gaps 0 10:2 40:1",
    "set fixtures 0 0:100 100:100:r 200:100",
    "set fixtures 1 0:75:p1 75:75:p2",
    "set patch 1 1 1 20 101",  # output 2: its pixels and its fixtures, each on its range
    "set patch 2 0 1 21 1",    # output 3: its fixtures alone
    "set patch 3 0 0",         # output 4: neither — scenes only
    "set net connected",
    "set ip 192.168.2.50",
]


# The same on a V2 shield: a RibBit line, whose Autodetect finds eight bars of 120.
SEED_V2 = ["set shield 2", "set chan 0 10 1 60", "set chan 1 8 3 64", "set chan 2 9 7 1"]
GOLDEN_V2 = {"channel1_ribbit": [0, 1, 0], "channel3_dmx512": [0, 1, 2], "ribbit": [0, 1, 0, 1], "bars": [0, 1, 0, 1, 2],
             "bar": [0, 1, 0, 1, 2, 2]}


class Emu:
    def __init__(self, binary):
        env = dict(os.environ, SDL_VIDEODRIVER=os.environ.get("SDL_VIDEODRIVER", "dummy"))
        self.p = subprocess.Popen([binary, "--headless"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, text=True, env=env, bufsize=1)
        self.steps = 0

    def cmd(self, c):
        self.p.stdin.write(c + "\n")
        self.steps += 1

    def state(self):
        self.cmd("state")
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise RuntimeError("emulator exited")
            line = line.strip()
            if line.startswith("{"):
                return json.loads(line)
            if line.startswith("error"):
                raise RuntimeError(line)

    def shot(self, path):
        self.cmd("shot " + path)
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise RuntimeError("emulator exited")
            if line.startswith("ok shot") or line.startswith("error"):
                return

    def close(self):
        self.cmd("quit")
        self.p.stdin.close()
        self.p.wait(timeout=10)


def dump(emu, what):
    """The JSON line of one of the emulator's `dump` commands."""
    emu.cmd("dump " + what)
    while True:
        line = emu.p.stdout.readline()
        if not line:
            raise RuntimeError("emulator exited")
        if line.startswith("{"):
            return json.loads(line)


def home(emu):
    for _ in range(12):
        if emu.state()["screen"] == "Home":
            return
        emu.cmd("longclick")
    raise RuntimeError("could not get back HOME")


def goto(emu, path):
    """Replay `path` (one cursor per level) from HOME."""
    home(emu)
    for cur in path:
        for _ in range(60):
            emu.cmd("left")
        for _ in range(cur):
            emu.cmd("right")
        emu.cmd("click")
    return emu.state()


def count_rows(emu):
    for _ in range(60):
        emu.cmd("left")
    last = -1
    for _ in range(80):
        c = emu.state()["cursor"]
        if c == last:
            return c + 1
        last = c
        emu.cmd("right")
    return last + 1


# Rows whose value stays as it is: the rows after them depend on it (a scene
# part moved onto a group has no outputs to toggle).
KEEP = {("ScenePartMenu", 0)}


def crawl(emu, seen):
    menus = [("MainMenu", [0])]  # (name, path) queue
    explored = set()
    # A menu is walked once — its rows are the same wherever it is opened
    # from — but for the channel menus, whose rows follow the protocol, and the
    # control slots, whose rows follow the function.
    every_time = ("ChannelMenu", "GapsMenu", "ControlSlotMenu")
    while menus:
        name, path = menus.pop(0)
        key = (name, tuple(path))
        st = goto(emu, path)
        again = name not in every_time and name in {n for n, _ in explored}
        if st["screen"] != name or key in explored or again or len(path) > 6:
            continue
        explored.add(key)
        seen.add(name)
        rows = count_rows(emu)
        for i in range(rows):
            st = goto(emu, path + [i])
            scr = st["screen"]
            seen.add(scr)
            if scr.startswith("Edit"):
                # One step up in the end — and a switch that is on stays on,
                # or the rows it opens would never be walked.
                for c in ("right", "left") if (name, i) in KEEP else ("right", "left", "right"):
                    emu.cmd(c)
                if scr == "EditValue":
                    emu.cmd("click")  # commit: exercises commit_edit
                    after = emu.state()["screen"]
                    seen.add(after)
                    if after.startswith("Edit"):  # chained editor (dead px length)
                        emu.cmd("click")
                else:
                    emu.cmd("longclick")  # cancel
            elif scr.endswith("Menu") and scr != name and scr != "MainMenu":
                # Only descend: a Back row lands on the parent (already queued).
                if scr in every_time or scr not in {n for n, _ in explored}:
                    menus.append((scr, path + [i]))
            elif scr in ("Stats", "About", "PixelRefresh"):
                emu.cmd("longclick")
    return explored


def protocols(emu, output):
    """Every protocol the wheel gives on that output, from Off up, back to Off."""
    out = []
    goto(emu, [0, 1, output, 0])  # the first row opens the editor, a click closes it
    for turn in ["left"] * 13 + ["right"] * 13 + ["left"] * 13:
        emu.cmd(turn)
        emu.cmd("click")
        out.append(dump(emu, f"chan {output}")["proto"])
        emu.cmd("click")
    return sorted(set(out))


def check_shields(binary, panel, update, golden):
    """DMX512 and RibBit are offered on a V2 shield only. A DMX512 port has an address and
    nothing else; the Autodetect of a line sets the output up."""
    bad = []
    for seed, expected in ([], list(range(9))), (["set shield 2"], list(range(11))):
        emu = Emu(binary)
        try:
            for c in seed:
                emu.cmd(c)
            got = protocols(emu, 0)
            if got != expected:
                bad.append(f"protocols {got} with {seed or 'a V1 shield'}")
        finally:
            emu.close()
    emu = Emu(binary)
    try:
        for c in SEED_V2:
            emu.cmd(c)
        goto(emu, [0, 1, 0, 1, 0])  # RibBit, the row under the protocol; Autodetect, its first
        if dump(emu, "chan 0")["pixels"] != 960:
            bad.append("Autodetect did not set the output up")
        rows = count_rows(emu)
        if rows != 4:  # the bars show once they are known
            bad.append(f"{rows} rows under RibBit")
        if goto(emu, [0, 1, 0, 1, 1])["screen"] != "EditValue":
            bad.append("the rate of RibBit does not open an editor")
        emu.cmd("click")
        if goto(emu, [0, 1, 2])["screen"] != "ChannelMenu" or count_rows(emu) != 4:
            bad.append("a DMX512 port has other rows than its protocol, its universe and its first channel")
        # Its fixtures are its bars, set all at once or one by one: brightness, white
        # LED, grouping, direction. Their size is their own.
        if goto(emu, [0, 1, 0, 1, 2])["screen"] != "BarsMenu" or count_rows(emu) != 10:
            bad.append("RibBit does not list its eight bars")
        for bar in (0, 2):
            if goto(emu, [0, 1, 0, 1, 2, bar])["screen"] != "BarMenu" or count_rows(emu) != 5:
                bad.append(f"row {bar} of the bars is not their settings")

        def turn(path, steps):
            if goto(emu, path)["screen"] != "EditValue":
                bad.append(f"{path} does not open an editor")
            for _ in range(abs(steps)):
                emu.cmd("right" if steps > 0 else "left")
            emu.cmd("click")

        for row, steps in ((0, -10), (1, 1), (2, 2), (3, 1)):  # of them all
            turn([0, 1, 0, 1, 2, 0, row], steps)
        all_bars = dump(emu, "chan 0")["fixtures"]
        if len(set(map(tuple, (f[2:] for f in all_bars)))) != 1 or all_bars[0][2:] == [0, 0, 255, 1, 0]:
            bad.append(f"the bars are not all set the same: {all_bars}")
        for row, steps in ((0, 3), (1, 1), (2, -1), (3, -1)):  # of the second alone
            turn([0, 1, 0, 1, 2, 2, row], steps)
        now = dump(emu, "chan 0")["fixtures"]
        if [k for k in range(8) if now[k] != all_bars[k]] != [1] or any(
                now[1][k] == all_bars[1][k] for k in (2, 4, 5, 6)):
            bad.append(f"the second bar is not set alone: {now}")
        if golden:
            bad += compare_golden(emu, panel, update, GOLDEN_V2)
    finally:
        emu.close()
    return bad


def compare_golden(emu, panel, update, screens=GOLDEN):
    from PIL import Image, ImageChops  # pillow

    gdir = os.path.join(HERE, "golden", panel)
    os.makedirs(gdir, exist_ok=True)
    bad = []
    with tempfile.TemporaryDirectory() as tmp:
        for name, path in screens.items():
            goto(emu, path)
            bmp = os.path.join(tmp, name + ".bmp")
            emu.shot(bmp)
            img = Image.open(bmp).convert("RGB")
            ref = os.path.join(gdir, name + ".png")
            if update or not os.path.exists(ref):
                img.save(ref)
                continue
            if ImageChops.difference(img, Image.open(ref).convert("RGB")).getbbox():
                out = os.path.join(tempfile.gettempdir(), f"golden-{panel}-{name}.png")
                img.save(out)
                bad.append(f"{name} (got {out})")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("binary", nargs="?", default=os.path.join(HERE, "build", "pixfrog_emu"))
    ap.add_argument("--panel", default="nv3007", choices=["nv3007", "st7789"])
    ap.add_argument("--update-golden", action="store_true")
    ap.add_argument("--no-golden", action="store_true")
    args = ap.parse_args()

    emu = Emu(args.binary)
    for c in SEED:
        emu.cmd(c)
    seen = set()
    try:
        # Goldens first: they show the seeded state, not what the crawl edited.
        bad = [] if args.no_golden else compare_golden(emu, args.panel, args.update_golden)
        explored = crawl(emu, seen)
    finally:
        emu.close()
    bad += check_shields(args.binary, args.panel, args.update_golden, not args.no_golden)

    required = REQUIRED | TFT_ONLY
    missing = sorted(required - seen)
    print(f"crawl: {len(explored)} menus, {len(seen)} screens, {emu.steps} commands")
    ok = True
    if missing:
        print("CRAWL FAIL: never reached " + ", ".join(missing))
        ok = False
    if bad:
        print("GOLDEN FAIL: " + "; ".join(bad))
        ok = False
    if ok:
        print("CRAWL OK")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
