#!/usr/bin/env python3
"""Identify blink, gamma/wb persistence, backup/restore round-trip."""
import json, sys, time
from pixfrog_uart import Board, Checks, http, main_guard


def run(board: Board):
    c = Checks("identify_gamma_backup")
    web_was_on = board.get("global", "web_enabled") == "1"  # restored at the end
    board.cmd("global web_enabled 1")
    board.cmd("ch 0 protocol WS2815")
    board.cmd("ch 0 universe 1")
    c.check("link up", board.wait_link())

    board.cmd("identify 0 6")
    seen = set()
    for _ in range(6):
        board.cmd("status")
        d = board.get("pixr 0 0 3", "data")
        if d:
            seen.add(d)
        time.sleep(0.3)
    c.check("identify blinks white/black", "ffffff" in seen and "000000" in seen)
    board.cmd("identify stop")
    time.sleep(0.2)
    board.cmd("dmxw 1 1 445566")
    board.cmd("status")
    c.check("decode resumes after identify", board.get("pixr 0 0 3", "data") == "445566")

    board.cmd("ch 0 gamma_x10 22")
    board.cmd("fix 0 all wb ffd0a0")
    out = board.cmd("ch 0")
    c.check("gamma readback", board.kv(out, "gamma_x10") == "22")
    c.check("wb readback", "wb=ffd0a0" in board.cmd("fix 0 1"))

    home_before = board.get("global", "home_timeout_s")
    code, bk = http("/api/backup")
    if code != 200:  # first TCP after a reboot can hit a cold NAT ARP entry
        time.sleep(2)
        code, bk = http("/api/backup")
    try:
        j = json.loads(bk)
        ok = (j.get("backup_version") == 4 and "triggers" in j and len(j["channels"]) == 8
              and j["channels"][0]["gamma_x10"] == 22 and "hash" not in bk)
    except Exception:
        ok = False
    c.check("backup JSON complete (no password hash)", code == 200 and ok)
    open("/tmp/pixfrog-backup.json", "w").write(bk)

    board.cmd("ch 0 gamma_x10 30")
    board.cmd("global home_timeout_s 45" if home_before != "45" else "global home_timeout_s 46")
    code, body = http("/api/restore", "-X", "POST", "-H", "Content-Type: application/json",
                      "--data-binary", "@/tmp/pixfrog-backup.json")
    c.check("restore accepted", code == 200 and '"ok":true' in body)
    time.sleep(0.3)
    c.check("restore brings gamma back", board.get("ch 0", "gamma_x10") == "22")
    c.check("restore brings home_timeout_s back",
            board.get("global", "home_timeout_s") == home_before)

    board.cmd("ch 0 gamma_x10 10")
    board.cmd("fix 0 all wb ffffff")
    if not web_was_on:
        board.cmd("global web_enabled 0")
    return c.finish()


if __name__ == "__main__":
    sys.exit(main_guard(run))
