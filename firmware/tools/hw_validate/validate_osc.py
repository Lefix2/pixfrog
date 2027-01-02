#!/usr/bin/env python3
"""OSC end to end: nothing heard while it is off, then a scene, its four colours
one by one, the master, the blackout and the tempo; the same four colours from a
desk on the control universe; and who wins first: the desk or OSC, a look or the
pixels of the network."""
import sys
import time

from pixfrog_uart import Board, Checks, artnet_dmx, main_guard, osc, prime_network, udp_send

OSC_PORT = 8000
CTRL_UNI = 20
FOUR = [(255, 80, 0), (0, 200, 120), (120, 0, 255), (90, 90, 90)]
BLACK = (0, 0, 0)


def run(board: Board):
    c = Checks("osc")
    board.cmd("global osc_enabled 0")
    board.cmd("global priority dmx,osc,pixels")
    board.cmd("scene stop")
    board.cmd("show look clear")
    board.cmd("show fade 0")
    board.cmd("ch 0 protocol WS2815")
    board.cmd("ch 0 order RGB")
    board.cmd("ch 0 fixtures 1:60")
    board.cmd("ch 0 universe 1")
    fixture_ctl = board.get("ch 0", "fixture_ctl")
    board.cmd("ch 0 fixture_ctl 0")  # pixels alone: a fixture dimmer elsewhere would black them
    board.cmd("fx set 0 solid c86432 0 0")
    board.cmd("scene clear 0")
    board.cmd("scene part 0 all 0")
    c.check("link up", board.wait_link())
    prime_network()

    px = lambda: board.get("pixr 0 0 3", "data")
    count = lambda key: int(board.get("stats", key) or 0)

    def strip():
        data = bytes.fromhex(board.get("pixr 0 0 180", "data") or "")
        return list(zip(data[0::3], data[1::3], data[2::3]))

    def brightest():
        return max(strip(), key=max, default=BLACK)

    def shade(p, colour):
        """`p` is `colour`, dimmed by the soft edge of a blob at most."""
        k = max(p) / max(colour)
        return k > 0.5 and all(abs(a - k * b) <= 2 for a, b in zip(p, colour))

    def say(address, *args):
        # Sent again and again, as the WSL NAT drops lone datagrams: none of
        # what is asked here adds up.
        udp_send(osc("/pixfrog/" + address, *args), OSC_PORT, repeat=4)
        time.sleep(0.3)

    heard = count("osc_messages")
    say("scene", 1)
    c.check("off: nothing is heard", count("osc_messages") == heard)
    board.cmd("global osc_enabled 1")
    time.sleep(0.5)

    say("scene", 1)
    c.check("a scene by its number", px() == "c86432")
    say("color/1", (0, 80, 160))
    c.check("its first colour", px() == "0050a0")
    say("color/1/r", 1.0)
    c.check("the red of it alone", px() == "ff50a0")
    say("release")
    c.check("given back", px() == "c86432")
    say("master", 0.5)
    c.check("the master, as a share", board.get("show", "grand") == "50")
    say("master", 100)
    say("blackout", 1)
    c.check("blackout", px() == "000000")
    say("blackout", 0)
    say("bpm", 128.0)
    c.check("the tempo", board.get("show", "bpm10") == "1280")
    say("bpm", 120.0)
    refused = count("osc_refused")
    say("scene", "no such scene")
    c.check("a scene that is not there is refused", count("osc_refused") > refused)

    # The four colours of an effect: still blobs, all of them black but one.
    board.cmd("fx set 1 blobs ff0000,00ff00,0000ff,ffffff 0 4")
    board.cmd("scene clear 1")
    board.cmd("scene part 1 all 1")
    say("scene", 2)
    for k, colour in enumerate(FOUR):
        say("colors", *(colour if i == k else BLACK for i in range(4)))
        p = brightest()
        c.check(f"OSC: colour {k + 1} of 4 {p}", shade(p, colour))

    # The same from a desk, twelve channels, over the black that OSC asks for.
    board.cmd("ctrl clear")
    for k in range(4):
        for fn in ("red", "green", "blue"):
            board.cmd(f"ctrl add {fn} all index={k}")
    board.cmd(f"ctrl universe {CTRL_UNI}")
    board.cmd("ctrl address 1")
    board.cmd("ctrl enable 1")

    def desk(k):
        slots = [v for i in range(4) for v in (FOUR[i] if i == k else BLACK)]
        for _ in range(8):
            udp_send(artnet_dmx(CTRL_UNI, slots), 6454)
            time.sleep(0.04)

    say("colors", *[BLACK] * 4)
    for k, colour in enumerate(FOUR):
        desk(k)
        p = brightest()
        c.check(f"DMX: colour {k + 1} of 4, over OSC's {p}", shade(p, colour))
    board.cmd("global priority osc,dmx,pixels")
    desk(0)
    c.check("OSC first: its colours win", brightest() == BLACK)
    say("release")
    desk(0)
    # The desk asks for the first only: the others are the scene's own again.
    c.check("what OSC lets go of is the desk's again", any(shade(p, FOUR[0]) for p in strip()))
    board.cmd("ctrl preset simple")
    board.cmd("ctrl enable 0")
    board.cmd("global priority dmx,osc,pixels")

    # The pixels of the network under the scene, then over it.
    def pixels(seconds):
        t0 = time.time()
        while time.time() - t0 < seconds:
            udp_send(artnet_dmx(1, [0x11, 0x22, 0x33] * 60), 6454)
            time.sleep(0.04)

    say("scene", 1)
    pixels(1)
    c.check("a look hides the pixels", px() == "c86432")
    board.cmd("global priority pixels,dmx,osc")
    pixels(1)
    c.check("pixels first: they cover it", px() == "112233")
    time.sleep(4.5)
    c.check("it comes back once they stop", px() == "c86432")

    board.cmd("scene stop")
    board.cmd("global priority dmx,osc,pixels")
    board.cmd("global osc_enabled 0")  # restore opt-in default
    board.cmd(f"ch 0 fixture_ctl {fixture_ctl}")
    return c.finish()


if __name__ == "__main__":
    sys.exit(main_guard(run))
