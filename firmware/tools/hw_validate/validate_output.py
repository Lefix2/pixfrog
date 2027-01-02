#!/usr/bin/env python3
"""Output timing and layout: refresh rate bounds (20..120 Hz) and the rate the
render loop actually holds, also under the looks that cost the most, across the
stage on eight full outputs; dead-pixel gaps (console round-trip, persistence,
logical pixels unaffected). The dark LEDs on the wire are checked with a
capture: nrz_decode.py --gaps (see README)."""
import re
import sys
import time

from pixfrog_uart import Board, Checks, main_guard


def fps_after(board, hz, settle=3.0):
    board.cmd(f"global refresh_hz {hz}")
    time.sleep(settle)
    v = board.get("stats", "current_fps")
    return int(v) if v and v.isdigit() else -1


def crossed_stage(board, c):
    """Eight outputs of 512 pixels under the effects worked out LED by LED."""
    before = [(board.get(f"ch {n}", "protocol") or "Off", board.get(f"ch {n}", "fixtures") or "1:60")
              for n in range(8)]
    for n in range(8):
        board.cmd(f"ch {n} protocol WS2815")
        board.cmd(f"ch {n} fixtures 1:512")
    looks = ("fire ff3000 128 60", "blobs ff0000,0000ff 128 4", "twinkle ffffff 128 128")
    board.cmd("scene clear 0")
    for look in looks:
        board.cmd(f"fx set 0 {look}")
        board.cmd("scene part 0 all 0 across=sweep turn=30")
        board.cmd("scene play 0")
        fps = fps_after(board, 60)
        stats = board.cmd("stats")
        took, most = (int(board.kv(stats, k) or 0)
                      for k in ("render_decode_us", "render_decode_max_us"))
        c.check(f"{look.split()[0]} across eight outputs holds 60 Hz ({fps} fps, "
                f"{took} us a frame, {most} at worst)", abs(fps - 60) <= 3)
    # The most a box can be asked: a look on every layer, and a trigger over them.
    for n, look in enumerate(looks):
        board.cmd(f"fx set {n} {look}")
    for layer in range(4):
        board.cmd(f"scene part 0 all {layer % 3} layer={layer} across=sweep turn=30")
    board.cmd("scene play 0")
    for layer, blend in enumerate(("cover", "add", "max", "mask")):
        board.cmd(f"show layer {layer} 220 {blend}")
    board.cmd("trigger press 0")
    fps = fps_after(board, 60)
    took = board.get("stats", "render_decode_us")
    c.check(f"four layers and a trigger hold 50 Hz ({fps} fps, {took} us a frame)", fps >= 50)
    board.cmd("trigger off 0")
    free = re.search(r"task=compose .*stack_free=(\d+)", board.cmd("tasks"))
    c.check(f"compose keeps 512 bytes of its stack ({free and free[1]})",
            free is not None and int(free[1]) >= 512)
    board.cmd("scene stop")
    board.cmd("scene clear 0")
    board.cmd("scene part 0 all 0")
    for n, (protocol, fixtures) in enumerate(before):
        board.cmd(f"ch {n} fixtures {fixtures}")
        board.cmd(f"ch {n} protocol {protocol}")


def run(board: Board):
    c = Checks("output")
    before_hz = board.get("global", "refresh_hz")
    board.cmd("ch 0 protocol WS2815")
    board.cmd("ch 0 universe 1")
    board.cmd("ch 0 gaps -")
    board.cmd("ch 0 fixtures 1:60")

    # ── refresh bounds + held rate ──────────────────────────────────────────
    c.check("refresh 19 refused", "ERR" in board.cmd("global refresh_hz 19"))
    c.check("refresh 121 refused", "ERR" in board.cmd("global refresh_hz 121"))
    for hz in (20, 45, 120):
        fps = fps_after(board, hz)
        c.check(f"refresh {hz} Hz holds ({fps} fps, ±10 %)", abs(fps - hz) <= max(2, hz // 10))

    # The LEDs of an output are what its fixtures add up to, and more of them
    # than the frame rate drives are kept (non-destructive clamp).
    board.cmd("global refresh_hz 120")
    c.check("the LED count is not a setting", "ERR" in board.cmd("ch 0 pixels 1024"))
    board.cmd("ch 0 fixtures 1:500,501:524")
    c.check("1024 px kept at 120 Hz", board.get("ch 0", "pixels") == "1024")
    board.cmd("ch 0 fixtures 1:60")

    crossed_stage(board, c)

    # ── dead-pixel gaps ─────────────────────────────────────────────────────
    c.check("gaps set", "OK" in board.cmd("ch 0 gaps 2:1,10:3"))
    c.check("gaps read back", board.get("ch 0", "gaps") == "2:1,10:3")
    c.check("overlapping gaps merged", "OK" in board.cmd("ch 0 gaps 20:2,21:3")
            and board.get("ch 0", "gaps") == "20:4")
    c.check("malformed gaps refused", "ERR" in board.cmd("ch 0 gaps 0:1"))
    board.cmd("ch 0 gaps 2:1,10:3")
    board.cmd("dmxw 1 1 aabbccddeeff")
    board.cmd("status")
    c.check("logical pixels unaffected by gaps",
            board.get("pixr 0 0 6", "data") == "aabbccddeeff")
    c.check("reboot (gaps)", board.reboot_and_resync())
    c.check("gaps survive reboot", board.get("ch 0", "gaps") == "2:1,10:3")
    fps = fps_after(board, 60)
    c.check(f"render holds 60 Hz with gaps ({fps} fps)", abs(fps - 60) <= 6)

    # ── restore ─────────────────────────────────────────────────────────────
    board.cmd("ch 0 gaps -")
    board.cmd(f"global refresh_hz {before_hz or 60}")
    return c.finish()


if __name__ == "__main__":
    sys.exit(main_guard(run))
