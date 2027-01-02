#!/usr/bin/env python3
"""Drives the fixture and scene editors of the device menu and checks what
they stored (the emulator's `dump chan` / `dump scene`): the one
fixture an output starts with, a split, a fixture kept clear of its neighbours,
the output growing with a new fixture, the DMX layout and a fixture's profile; a
scene's parts, their outputs handed from one part to the other, the effect, its
colours, fixture mode and direction, its way across the stage, a part on a
group, the name, a new scene and its removal.

    tools/emulator/scenario_fixtures_scenes.py [build/pixfrog_emu]
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from crawl import Emu, dump, goto  # noqa: E402
from scenario_editors import click_until_leaves, expect  # noqa: E402

CH1 = [0, 1, 0]  # main menu → Rig → output 1: Proto, Fixtures, Dead px, …
CH_FIXTURES = 1
PATCH1 = [0, 3, 0, 0]  # main menu → DMX → Patch → output 1: Pixel map, Layout, Uni, DMX, Fixtures
SCENES = [0, 2, 0]  # main menu → Looks → Scenes (to edit)


def edit_to(emu, path, lo, hi, target):
    """Open the numeric editor at `path` (range lo..hi) and commit `target`."""
    st = goto(emu, path)
    expect(st["screen"] == "EditValue", f"{path} opens a value editor ({st})")
    for _ in range(400):
        cur = round(lo + emu.state()["gauge"] * (hi - lo))
        if cur == target:
            break
        emu.cmd("right" if cur < target else "left")
    expect(round(lo + emu.state()["gauge"] * (hi - lo)) == target, f"{path} reaches {target}")
    emu.cmd("click")


def pick(emu, path, steps):
    """Open the list editor at `path`, turn it `steps` detents and commit."""
    st = goto(emu, path)
    expect(st["screen"] == "EditValue", f"{path} opens a list editor ({st})")
    for _ in range(abs(steps)):
        emu.cmd("right" if steps > 0 else "left")
    emu.cmd("click")


def places(c):
    """[first LED from 0, LEDs, reversed, profile] of each fixture of a dump."""
    return [f[:4] for f in c["fixtures"]]


def fixtures(emu):
    fx = CH1 + [CH_FIXTURES]
    # An output is one fixture at least: F1, [Add], Split in, Back.
    expect(dump(emu, "chan 0")["fixtures"] == [[0, 300, 0, 0, 255, 1, 0]], "the output is one fixture")
    # First LED, LEDs, Bright, Group, Reversed, Back: nothing deletes the only one.
    st = goto(emu, fx + [0, 5])
    expect(st["screen"] == "FixturesMenu", f"the only fixture has no [Delete] ({st})")
    st = goto(emu, fx + [2])
    expect(st["screen"] == "EditValue" and st["gauge"] == 0, f"Split in starts at one ({st})")
    emu.cmd("longclick")
    # Five equal fixtures replace it. From two on, a first row sets them all.
    edit_to(emu, fx + [2], 1, 32, 5)
    c = dump(emu, "chan 0")
    expect(places(c) == [[k * 60, 60, 0, 0] for k in range(5)], f"split in five ({c})")
    # Fixture 2: mounted the other way round, shortened, then moved — only as
    # far as fixture 3 lets it.
    pick(emu, fx + [2, 4], 1)
    edit_to(emu, fx + [2, 1], 1, 60, 50)
    edit_to(emu, fx + [2, 0], 61, 71, 71)
    expect(places(dump(emu, "chan 0"))[1] == [70, 50, 1, 0], "fixture 2 reversed, 50 LEDs at 71")
    pick(emu, fx + [2, 4], 0)  # its Reversed row opens on ON
    expect(dump(emu, "chan 0")["fixtures"][1][2] == 1, "still reversed")
    # The settings of one, then of them all: Bright, Group, Reversed.
    edit_to(emu, fx + [2, 3], 1, 8, 3)
    got = [f[4:6] for f in dump(emu, "chan 0")["fixtures"]]
    expect(got == [[255, 1], [255, 3]] + [[255, 1]] * 3, f"fixture 2 alone in groups of three ({got})")
    edit_to(emu, fx + [0, 1], 1, 8, 2)
    pick(emu, fx + [0, 2], -1)
    c = dump(emu, "chan 0")
    expect([f[5] for f in c["fixtures"]] == [2] * 5 and not any(f[2] for f in c["fixtures"]),
           f"all in pairs, none reversed ({c})")
    edit_to(emu, fx + [0, 1], 1, 8, 1)
    # A sixth after the last: the output grows by it.
    st = goto(emu, fx + [6])
    expect(st["screen"] == "FixtureMenu", f"[Add] opens the new fixture ({st})")
    c = dump(emu, "chan 0")  # the ten LEDs left clear are nobody's pixels
    expect(c["pixels"] == 350 and places(c)[5] == [300, 60, 0, 0], f"the output grows ({c})")
    # The output's patch: two switches, each opening its own rows. Pixel map
    # (Layout, Uni, DMX) is on; Fixtures adds the fixtures' address and one
    # row a fixture, for its profile.
    pick(emu, PATCH1 + [1], 1)
    expect(dump(emu, "chan 0")["packing"] == 1, "layout: whole pixels")
    emu.cmd("set patch 0 1 0 2 9")  # a fixture address inside the output's own pixels (1-3)
    pick(emu, PATCH1 + [4], 1)
    c = dump(emu, "chan 0")
    expect(c["pixel_map"] and c["fixture_ctl"] and c["packing"] == 1, f"both ways at once ({c})")
    expect(c["fix"][0] > 3 and c["fix"][1] == 1, f"switched on over pixels: moved after them ({c})")
    emu.cmd("set patch 0 1 1 0 1")
    st = goto(emu, PATCH1 + [5])  # Fix uni: the net.sub.uni editor, on the fixtures' address
    expect(st["screen"] == "EditUni", f"Fix uni opens the universe editor ({st})")
    emu.cmd("click")
    emu.cmd("click")
    for _ in range(3):
        emu.cmd("right")
    expect(click_until_leaves(emu, "EditUni"), "the fixtures' universe commits")
    c = dump(emu, "chan 0")
    expect(c["fix"] == [3, 1] and c["uni"] == 1, f"fixtures on universe 3, pixels where they were ({c})")
    edit_to(emu, PATCH1 + [6], 1, 512, 21)
    expect(dump(emu, "chan 0")["fix"] == [3, 21], "fixtures from channel 21")
    st = goto(emu, PATCH1 + [7])  # … then F1
    expect(st["screen"] == "EditValue", f"a fixture row opens the profile picker ({st})")
    for _ in range(2):
        emu.cmd("right")
    emu.cmd("click")
    expect(places(dump(emu, "chan 0"))[0] == [0, 60, 0, 2], "fixture 1 on the third profile")
    goto(emu, PATCH1[:-1])  # the list shows both universes
    # Pixel map off: the fixtures alone — Pixel map, Fixtures, Fix uni, Fix DMX, F1…
    pick(emu, PATCH1 + [0], -1)
    c = dump(emu, "chan 0")
    expect(not c["pixel_map"] and c["fixture_ctl"] and c["packing"] == 1, f"fixtures alone ({c})")
    st = goto(emu, PATCH1 + [4])
    expect(st["screen"] == "EditValue", f"F1 follows the fixtures' address ({st})")
    emu.cmd("longclick")
    goto(emu, PATCH1[:-1])
    # Fixtures off too: the output listens to no universe — two switches and Back.
    pick(emu, PATCH1 + [1], -1)
    c = dump(emu, "chan 0")
    expect(not c["pixel_map"] and not c["fixture_ctl"], f"neither ({c})")
    st = goto(emu, PATCH1 + [2])
    expect(st["screen"] == "PatchListMenu", f"only Back is left ({st})")
    pick(emu, PATCH1 + [0], 1)
    c = dump(emu, "chan 0")
    expect(c["pixel_map"] and c["packing"] == 1 and c["uni"] == 1, f"pixel map on: as it was ({c})")
    pick(emu, PATCH1 + [0], 1)  # already on: nothing moves
    expect(dump(emu, "chan 0")["packing"] == 1, "pixel map on twice: still the layout")
    st = goto(emu, PATCH1[:-1] + [7])  # output 8 is off: nothing to patch, Back only
    expect(st["screen"] == "OutputPatchMenu", f"the patch of an output that is off ({st})")
    emu.cmd("click")
    expect(emu.state()["screen"] == "PatchListMenu", "it only leads back")
    st = goto(emu, PATCH1 + [5])  # output 1's Back row (Pixel map, Layout, Uni, DMX, Fixtures, Back)
    expect(st["screen"] == "PatchListMenu", f"Back from the patch ({st})")
    pick(emu, PATCH1 + [0], -1)  # the fixtures alone again, for what follows
    pick(emu, PATCH1 + [1], 1)
    goto(emu, fx + [1, 5])  # [Delete]
    c = dump(emu, "chan 0")
    expect(len(c["fixtures"]) == 5 and c["fixtures"][0][0] == 70, f"fixture 1 deleted ({c})")
    for back in (fx + [1, 6], fx + [8]):  # the Back rows: a fixture's, the list's
        st = goto(emu, back)
        expect(st["screen"] in ("FixturesMenu", "ChannelMenu"), f"Back climbs a level ({st})")

    # A strip the output cannot drive any longer: [Add] gives the new fixture
    # the LEDs that are left, then none.
    emu.cmd("set chan 0 1 1 1000")
    emu.cmd("set fixtures 0 0:1000")
    goto(emu, fx + [1])
    c = dump(emu, "chan 0")
    expect(c["pixels"] == 1024 and places(c)[1] == [1000, 24, 0, 0], f"the last 24 LEDs ({c})")
    goto(emu, fx + [3])
    expect(len(dump(emu, "chan 0")["fixtures"]) == 2, "no LED left: nothing added")
    # Thirty-two fill the list: [Add] is gone, Split in comes first after them.
    # What does not divide goes to the first ones.
    emu.cmd("set fixtures 0 0:50 50:50")
    edit_to(emu, fx + [4], 1, 32, 32)
    st = goto(emu, fx + [33])
    expect(st["screen"] == "EditValue" and len(dump(emu, "chan 0")["fixtures"]) == 32,
           f"a full list has no [Add] ({st})")
    c = dump(emu, "chan 0")
    expect([f[1] for f in c["fixtures"]] == [4] * 4 + [3] * 28 and c["pixels"] == 100,
           f"100 LEDs in 32 ({c})")
    emu.cmd("longclick")
    # A fixture keeps its length in the editors; one whose profile left the bank
    # is offered the first.
    emu.cmd("set fixtures 0 0:400:p7")
    st = goto(emu, fx + [0, 1])
    expect(st["screen"] == "EditValue" and round(1 + st["gauge"] * 1023) == 400,
           f"400 LEDs, of 1024 at the emulator's frame rate ({st})")
    emu.cmd("longclick")
    pick(emu, PATCH1 + [4], 0)
    expect(places(dump(emu, "chan 0")) == [[0, 400, 0, 0]], "the first profile")
    pick(emu, PATCH1 + [0], 1)  # pixel map alone again for the rest
    pick(emu, PATCH1 + [4], -1)
    c = dump(emu, "chan 0")
    expect(c["pixel_map"] and not c["fixture_ctl"], f"back to pixel mapping alone ({c})")
    # The list cut short from elsewhere while its second fixture is open: only
    # Back is left.
    emu.cmd("set fixtures 0 0:50 50:50")
    goto(emu, fx + [2])
    emu.cmd("set fixtures 0 0:50")
    emu.cmd("click")
    expect(emu.state()["screen"] == "FixturesMenu", "a fixture that is gone leads back")


def scenes(emu):
    # Scene 1: Name, its part, [Add part] (a group is free), [Play], [Stop],
    # [Delete]. A part: Plays on, Outputs (when on outputs), Effect, Colours,
    # Across (then Way and Phaser only when it crosses the stage), Fixtures (for
    # what stays on them), Reverse, [Delete].
    sc = SCENES + [0]
    expect(dump(emu, "scene 0")["parts"] == [[255, 0, 0, 0, -1, -1]], "scene 1 starts on every output")
    # Its part lets outputs 1 and 4 go...
    st = goto(emu, sc + [1, 1])
    expect(st["screen"] == "PartOutputsMenu", f"Outputs opens the toggles ({st})")
    emu.cmd("click")
    for _ in range(3):
        emu.cmd("right")
    emu.cmd("click")
    expect(dump(emu, "scene 0")["parts"] == [[0xF6, 0, 0, 0, -1, -1]], "outputs 1 and 4 left the part")
    # ... and [Add part] gives them to a second one, on its own effect, in the
    # second palette, mirrored and from the far end.
    st = goto(emu, sc + [2])
    expect(st["screen"] == "ScenePartMenu", f"[Add part] opens the new part ({st})")
    pick(emu, sc + [2, 2], 2)
    pick(emu, sc + [2, 3], 2)
    pick(emu, sc + [2, 5], 2)
    pick(emu, sc + [2, 6], 1)
    expect(dump(emu, "scene 0")["parts"] == [[0xF6, 0, 0, 0, -1, -1], [0x09, 2, 2, 1, -1, 1]],
           "part 2 as edited")
    # Part 2 across the stage: a sweep, upwards — a quarter turn back from the
    # right, past the end of the list — then its phaser alone, the pattern back on
    # its fixtures; circles have no way to go; and off again.
    def across():
        return dump(emu, "scene 0")["across"][1]
    pick(emu, sc + [2, 4], 1)
    expect(across() == [1, 0, 0], f"a sweep to the right ({across()})")
    pick(emu, sc + [2, 5], -6)
    expect(across() == [1, 270, 0], f"upwards ({across()})")
    pick(emu, sc + [2, 5], 7)
    expect(across() == [1, 15, 0], f"and round again ({across()})")
    pick(emu, sc + [2, 6], 1)
    pick(emu, sc + [2, 7], -1)
    expect(across() == [1, 15, 1] and dump(emu, "scene 0")["parts"][1][2] == 1,
           f"its phaser alone, the pattern chained ({across()})")
    pick(emu, sc + [2, 7], 1)
    pick(emu, sc + [2, 4], 1)
    expect(across() == [2, 15, 1], f"circles ({across()})")
    pick(emu, sc + [2, 5], -1)  # Phaser only: a row up, circles go every way
    expect(across() == [2, 15, 0], f"the whole effect in circles ({across()})")
    emu.cmd("set across 0 1 3 37")  # a way the web screen set, between two detents
    pick(emu, sc + [2, 5], 0)
    expect(across() == [3, 37, 0], f"a click alone keeps it ({across()})")
    pick(emu, sc + [2, 5], 1)
    expect(across() == [3, 45, 0], f"a detent leaves it ({across()})")
    pick(emu, sc + [2, 4], -3)
    expect(across() == [0, 0, 0], f"off the stage ({across()})")
    # Output 2 moves over to part 2; a part's last output stays.
    goto(emu, sc + [2, 1])
    emu.cmd("right")
    emu.cmd("click")
    expect(dump(emu, "scene 0")["parts"][1][0] == 0x0B, "part 2 took output 2")
    expect(dump(emu, "scene 0")["parts"][0][0] == 0xF4, "part 1 lost it")
    for o in range(8):  # every output of part 1 clicked: the last one holds
        goto(emu, sc + [1, 1])
        for _ in range(o):
            emu.cmd("right")
        if (0xF4 >> o) & 1:
            emu.cmd("click")
    p = dump(emu, "scene 0")["parts"]
    expect(len(p) == 2 and p[0][0] == 0x80, f"part 1 keeps its last output ({p})")
    # Part 1 along the first group; part 2 on that group too takes it over, and
    # goes back to outputs from there.
    pick(emu, sc + [1, 0], 1)
    p = dump(emu, "scene 0")["parts"]
    expect(p == [[0, 0, 0, 0, 0, -1], [0x0B, 2, 2, 1, -1, 1]], f"part 1 on the first group ({p})")
    pick(emu, sc + [2, 0], 1)
    p = dump(emu, "scene 0")["parts"]
    expect(p == [[0, 2, 2, 1, 0, 1]], f"part 2 took the group, part 1 is gone ({p})")
    pick(emu, sc + [1, 0], -1)
    p = dump(emu, "scene 0")["parts"]
    expect(p == [[0xFF, 2, 2, 1, -1, 1]], f"back on the outputs ({p})")
    # The name, a part removed.
    st = goto(emu, sc + [0])
    expect(st["screen"] == "EditString", f"Name opens the text editor ({st})")
    emu.cmd("right")
    expect(click_until_leaves(emu, "EditString"), "the name commits")
    expect(dump(emu, "scene 0")["name"] != "Scene 1", "the name changed")
    goto(emu, sc + [2])  # every output is taken: [Add part] opens on the first group
    p = dump(emu, "scene 0")["parts"]
    expect(p == [[0xFF, 2, 2, 1, -1, 1], [0, 0, 0, 0, 0, -1]], f"a new part on a group ({p})")
    goto(emu, sc + [1, 7])  # part 1 → [Delete]: part 2 closes up
    p = dump(emu, "scene 0")["parts"]
    expect(p == [[0, 0, 0, 0, 0, -1]], f"part 1 deleted, part 2 takes its place ({p})")
    pick(emu, sc + [1, 5], 1)  # its Reverse row, one up: no Outputs row on a group
    pick(emu, sc + [1, 0], -1)
    expect(dump(emu, "scene 0")["parts"] == [[0xFF, 0, 0, 1, -1, -1]], "on every output, reversed")
    # [New] appends a scene and opens it; [Delete] removes it again.
    st = goto(emu, SCENES + [8])
    expect(st["screen"] == "SceneEditMenu", f"[New] opens the new scene ({st})")
    d = dump(emu, "scene 8")
    expect(d["count"] == 9 and d["parts"] == [[255, 0, 0, 0, -1, -1]], f"a new scene ({d})")
    goto(emu, SCENES + [8, 5])
    expect(dump(emu, "scene 0")["count"] == 8, "the new scene is deleted")
    # Scene 8 plays an effect that left the bank: its editor offers the last. Down
    # past the first one, the colours alone.
    pick(emu, SCENES + [7, 1, 2], 0)
    fx = dump(emu, "scene 7")["parts"][0][1]
    expect(1 < fx < 31, f"a missing effect becomes the last ({fx})")
    pick(emu, SCENES + [7, 1, 2], -20)
    expect(dump(emu, "scene 7")["parts"][0][1] == -1, "a steady part")
    pick(emu, SCENES + [7, 1, 2], 1)
    expect(dump(emu, "scene 7")["parts"][0][1] == 0, "and the first effect after it")
    # The last palette and the last group have no name: the pickers number
    # them. On a group, the Colours row is the third.
    pick(emu, SCENES + [7, 1, 0], 3)
    pick(emu, SCENES + [7, 1, 2], 3)
    expect(dump(emu, "scene 7")["parts"][0][4:] == [2, 2], "scene 8 on the third group, in the third palette")
    # Back rows, from the innermost menu out (a group is free: an [Add part]
    # row sits before Play / Stop / Delete / Back).
    for back, where in ((SCENES + [0, 1, 1, 8], "ScenePartMenu"), (SCENES + [0, 1, 8], "SceneEditMenu"),
                        (SCENES + [0, 6], "SceneListMenu"), (SCENES + [9], "LooksMenu"),
                        (CH1 + [2, 1], "ChannelMenu")):  # and the dead-pixel list's
        st = goto(emu, back)
        expect(st["screen"] == where, f"Back from {back} lands on {where} ({st})")
    expect(dump(emu, "scene 0")["count"] == 8, "Back deletes nothing")
    # A scene deleted from elsewhere under the editors: each shows Back only.
    goto(emu, SCENES + [8])  # [New] → scene 9
    st = goto(emu, SCENES + [8, 1, 1])  # its part's outputs
    expect(st["screen"] == "PartOutputsMenu", f"scene 9's outputs ({st})")
    emu.cmd("set scenes 8")
    for where in ("ScenePartMenu", "SceneEditMenu", "SceneListMenu"):
        emu.cmd("click")
        st = emu.state()
        expect(st["screen"] == where, f"a scene that is gone leads back to {where} ({st})")


def main():
    binary = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "build", "pixfrog_emu")
    emu = Emu(binary)
    for c in ("set chan 0 1 1 300", "set net connected", "set ip 192.168.2.50"):
        emu.cmd(c)
    try:
        fixtures(emu)
        scenes(emu)
    finally:
        emu.close()
    print("SCENARIO OK")


if __name__ == "__main__":
    main()
