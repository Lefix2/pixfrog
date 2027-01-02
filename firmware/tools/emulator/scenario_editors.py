#!/usr/bin/env python3
"""Drives what the crawler only cancels or never reaches: commits the text,
IP and universe editors, the network/traffic states of HOME, the stats/about
pages, the FSEQ file browser on a fake SD card, and the show-control rows.
Asserts the committed values through the menu state.

    tools/emulator/scenario_editors.py [build/pixfrog_emu]
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from crawl import Emu, dump, goto, home  # noqa: E402

# Main: Show, Looks, Rig, DMX, Box. Rig: outputs 1-8, Refresh, Test pattern.
# DMX: Patch, Control uni, Auto-patch. Box: Network, Settings, About.
MAIN_SHOW, MAIN_RIG, MAIN_LOOKS, MAIN_DMX, MAIN_BOX, MAIN_BACK = 0, 1, 2, 3, 4, 5
NETWORK, SETTINGS, ABOUT = [MAIN_BOX, 0], [MAIN_BOX, 1], [MAIN_BOX, 2]
PATCH1 = [MAIN_DMX, 0, 0]  # output 1's patch: Pixel map, Layout, Uni, DMX, Fixtures
CONTROL = [MAIN_DMX, 1]
SETTINGS_STATS = 4  # after Bright, Idle dim, Dim after, Refresh px (no speaker here)


def expect(cond, what):
    if not cond:
        raise SystemExit(f"SCENARIO FAIL: {what}")


def click_until_leaves(emu, screen, limit=80):
    for _ in range(limit):
        emu.cmd("click")
        if emu.state()["screen"] != screen:
            return True
    return False


def main():
    binary = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "build", "pixfrog_emu")
    emu = Emu(binary)
    for c in ("set chan 0 1 1 300", "set net connected", "set ip 192.168.2.50"):
        emu.cmd(c)
    try:
        # HOME in every network state and with big traffic counters.
        for net in ("acquiring", "error", "disconnected", "connected"):
            emu.cmd(f"set net {net}")
            emu.shot(os.devnull)
        for pkts in (2_500_000, 1_500_000_000, 42):
            emu.cmd(f"set pkts {pkts}")
            emu.shot(os.devnull)

        # Text editor: walk to the end and validate (Name).
        st = goto(emu, [0] + NETWORK + [5])
        expect(st["screen"] == "EditString", f"Name opens the text editor ({st})")
        emu.cmd("right")  # change the first character
        expect(click_until_leaves(emu, "EditString"), "text editor commits")
        # At the DONE position, rotate back once, then validate (Long).
        goto(emu, [0] + NETWORK + [6])
        for _ in range(70):
            emu.cmd("click")
            if emu.state()["screen"] != "EditString":
                break
        # IP editor: every octet, then commit (IP, then Mask with a step back).
        st = goto(emu, [0] + NETWORK + [1])
        expect(st["screen"] == "EditIp", "IP opens the address editor")
        emu.cmd("right")
        expect(click_until_leaves(emu, "EditIp"), "IP editor commits")
        goto(emu, [0] + NETWORK + [2])
        for _ in range(4):
            emu.cmd("click")
        emu.cmd("left")  # back from DONE to the last octet
        expect(click_until_leaves(emu, "EditIp"), "mask editor commits")
        # Universe editor on output 1's patch (net.sub.uni segments).
        st = goto(emu, [0] + PATCH1 + [2])
        expect(st["screen"] == "EditUni", f"Uni opens the universe editor ({st})")
        emu.cmd("right")
        for _ in range(3):
            emu.cmd("click")
        emu.cmd("left")
        expect(click_until_leaves(emu, "EditUni"), "universe editor commits")

        # Stats (under Settings) and About: a click returns to their menu.
        for path, screen, back in (([0] + SETTINGS + [SETTINGS_STATS], "Stats", "SettingsMenu"),
                                   ([0] + ABOUT, "About", "BoxMenu")):
            st = goto(emu, path)
            expect(st["screen"] == screen, f"{screen} opens")
            emu.cmd("click")
            expect(emu.state()["screen"] == back, f"{screen} click returns")

        # Sounds: what a press means (+1 confirm, -1 cancel) and the gauge level.
        home(emu)
        st = emu.state()
        expect(st["click"] == 1 and st["long"] == 0, f"HOME: a click confirms, no long sound ({st})")
        st = goto(emu, [0])
        expect(st["long"] == -1, "a long press in the menu cancels")
        for _ in range(MAIN_BACK):
            emu.cmd("right")
        expect(emu.state()["click"] == -1, "the [Back] row cancels")
        st = goto(emu, [0] + SETTINGS + [SETTINGS_STATS])
        expect(st["click"] == -1, "a click on Stats goes back: cancel")
        # Speaker: Volume appears in Settings, its gauge pitch follows the value.
        emu.cmd("set speaker 1")
        st = goto(emu, [0] + SETTINGS + [SETTINGS_STATS])
        expect(st["screen"] == "EditValue", f"Volume sits before Nerd stats ({st})")
        expect(st["gauge"] == 0.0, f"volume off: the gauge at its low bound ({st})")
        before = st["fp"]
        emu.cmd("right")
        st = emu.state()
        expect(abs(st["gauge"] - 0.05) < 1e-3 and st["fp"] != before, f"a step moves it ({st})")
        expect(st["click"] == 1, "committing confirms")
        emu.cmd("click")
        st = goto(emu, [0] + SETTINGS + [SETTINGS_STATS])  # back in: 5 % kept
        expect(abs(st["gauge"] - 0.05) < 1e-3, f"the volume was saved ({st})")
        emu.cmd("left")
        emu.cmd("click")
        emu.cmd("set speaker 0")

        # FSEQ browser on a fake SD card: play a file, see it starred, stop.
        emu.cmd("set sd 3")
        # Scenes, Triggers, Effect, Colours, Tempo, Master, Blackout, Strobe, Fade, FSEQ
        st = goto(emu, [0, MAIN_SHOW, 9])
        expect(st["screen"] == "FSeqMenu", "FSEQ node opens")
        emu.cmd("click")  # show1.fseq
        emu.shot(os.devnull)
        for _ in range(3):
            emu.cmd("right")
        emu.cmd("click")  # [Stop]
        emu.cmd("set sd 0")

        # Show control rows: blackout on (HOME shows BO), master below 100 %.
        goto(emu, [0, MAIN_SHOW, 6])  # Blackout: toggles on click
        home(emu)
        emu.shot(os.devnull)
        goto(emu, [0, MAIN_SHOW, 6])
        st = goto(emu, [0, MAIN_SHOW, 5])  # Master
        expect(st["screen"] == "EditValue", "Master opens a value editor")
        emu.cmd("left")
        expect(dump(emu, "show")["grand"] < 100, "the strips follow the knob")
        emu.cmd("longclick")
        expect(dump(emu, "show")["grand"] == 100, "a long press puts the level back")
        goto(emu, [0, MAIN_SHOW, 5])
        emu.cmd("left")
        emu.cmd("click")
        expect(dump(emu, "show")["grand"] < 100, "a click keeps it")
        home(emu)
        emu.shot(os.devnull)

        # The look of the moment: seen while the knob turns, kept on the click,
        # gone on a long press or when the menu is left alone.
        goto(emu, [0, MAIN_SHOW, 2])  # Effect: Scene's, Black, Steady, then the bank
        for _ in range(5):
            emu.cmd("right")
        expect(dump(emu, "show")["look"] == [2, -1], "the strips show the third effect")
        emu.cmd("longclick")
        expect(dump(emu, "show")["look"] == [-3, -1], "a long press lets it go")
        goto(emu, [0, MAIN_SHOW, 2])
        for _ in range(2):
            emu.cmd("right")
        emu.cmd("click")
        goto(emu, [0, MAIN_SHOW, 3])  # Colours: Scene's, then the palettes
        for _ in range(3):
            emu.cmd("right")
        emu.cmd("click")
        expect(dump(emu, "show")["look"] == [-1, 2], "steady, in the third palette")
        emu.shot(os.devnull)
        goto(emu, [0, MAIN_SHOW, 3])
        emu.cmd("left")
        expect(dump(emu, "show")["look"] == [-1, 1], "the second one while the knob turns")
        emu.cmd("idle")
        show = dump(emu, "show")
        expect(show["look"] == [-1, 2], f"left alone: as it was ({show})")
        goto(emu, [0, MAIN_SHOW, 4])  # Tempo
        emu.cmd("right")
        expect(dump(emu, "show")["bpm"] == 121, "the tempo follows the knob")
        emu.cmd("click")
        goto(emu, [0, MAIN_SHOW, 0, 0])  # the first scene
        expect(dump(emu, "show")["scene"] == 0, "the first scene plays")
        # A trigger: a click starts it, the next one ends it.
        goto(emu, [0, MAIN_SHOW, 1, 1])
        expect(dump(emu, "show")["triggers"] == 2, "the second trigger is on")
        emu.cmd("click")
        expect(dump(emu, "show")["triggers"] == 0, "and off")
        home(emu)
        emu.shot(os.devnull)
        for back in (2, 3):  # both back to the scene's
            goto(emu, [0, MAIN_SHOW, back])
            for _ in range(10):
                emu.cmd("left")
            emu.cmd("click")
        expect(dump(emu, "show")["look"] == [-3, -1], "the scene's again")

        # DMX control slots: the rows that follow the function — a master's
        # 16-bit switch, a colour's number.
        ctl = [0] + CONTROL  # Enabled, Universe, Address, Preset, then the slots
        st = goto(emu, ctl + [4, 2])  # slot 1 is a master
        expect(st["screen"] == "EditValue", f"16-bit opens an editor ({st})")
        emu.cmd("left")
        emu.cmd("click")
        st = goto(emu, ctl + [5, 0])  # slot 2: blackout → red
        expect(st["screen"] == "EditValue", f"Function opens an editor ({st})")
        for _ in range(5):
            emu.cmd("right")
        emu.cmd("click")
        for row, what in ((1, "Plays on"), (2, "Layer"), (3, "Colour #")):
            st = goto(emu, ctl + [5, row])
            expect(st["screen"] == "EditValue", f"a colour slot has a {what} row ({st})")
            emu.cmd("right")
            emu.cmd("click")
        goto(emu, ctl + [5, 0])
        for _ in range(40):  # the last functions: a trigger has a number, a layer itself
            emu.cmd("right")
        emu.cmd("click")
        st = goto(emu, ctl + [5, 1])
        expect(st["screen"] == "EditValue", f"a layer's level has a Layer row ({st})")
        emu.cmd("click")
        goto(emu, ctl + [5, 0])
        emu.cmd("left")
        emu.cmd("click")
        st = goto(emu, ctl + [5, 1])
        expect(st["screen"] == "EditValue", f"a trigger slot has a Trigger # row ({st})")
        emu.cmd("click")
    finally:
        emu.close()
    print("SCENARIO OK: editors")


if __name__ == "__main__":
    main()
