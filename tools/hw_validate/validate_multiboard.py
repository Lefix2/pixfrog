#!/usr/bin/env python3
"""Two boxes on one LAN: the hub (tabs, overview, a sibling's UI), a live command
passed on to the sibling, and the pixfrog.local hand-over — the preferred box
takes the alias, and when the holder vanishes the other one takes it back
(~45 s).

The serial board (PORT, BOARD_IP) and its sibling (OTHER_IP), both with the
web UI on and no password. Both boxes' hub_preferred and the sibling's
follow_live are restored. Not in run_all's default list."""
import json, os, sys, time, urllib.request
from pixfrog_uart import Board, Checks, BOARD_IP, main_guard

OTHER = os.environ.get("OTHER_IP", "")


def get(ip, path):
    try:
        with urllib.request.urlopen(f"http://{ip}{path}", timeout=2) as r:
            return json.loads(r.read())
    except Exception:
        return None


def post(ip, path, body):
    req = urllib.request.Request(f"http://{ip}{path}", data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=5) as r:
        return r.status


def alias(ip):
    st = get(ip, "/api/status")
    return st.get("alias") if st else None


def wait(cond, limit):
    t0 = time.time()
    while time.time() - t0 < limit:
        if cond():
            return time.time() - t0
        time.sleep(1)
    return None


def run(board: Board):
    c = Checks("multiboard")
    if not OTHER:
        c.check("OTHER_IP set (the sibling's address)", False)
        return c.finish()
    me, other = BOARD_IP, OTHER
    c.check("link up", board.wait_link())
    c.check("both see each other", wait(lambda: all(
        isinstance(get(ip, "/api/peers"), list) and len(get(ip, "/api/peers")) == 2 for ip in (me, other)), 60) is not None)
    with urllib.request.urlopen(f"http://{me}/api/status", timeout=2) as r:
        cors = r.headers.get("Access-Control-Allow-Origin")
    c.check(f"status readable cross-origin (Access-Control-Allow-Origin: {cors})", cors == "*")
    c.check("exactly one box holds pixfrog.local",
            wait(lambda: [alias(me), alias(other)].count(True) == 1, 60) is not None)

    settings = (get(other, "/api/config") or {}).get("global", {})

    def there(key):
        return ((get(other, "/api/status") or {}).get("show") or {}).get(key)

    def along(show):  # as the Live screen of this box does with both on it
        post(me, "/api/show", {"boxes": [{"ip": other, "show": show}]})

    grand, bpm = there("grand"), there("bpm")
    try:
        post(other, "/api/global", {"follow_live": False})
        along({"master": 40, "bpm": 90})
        time.sleep(1)
        c.check("the sibling is played only when it allows it", there("grand") == grand)
        post(other, "/api/global", {"follow_live": True})
        along({"master": 40, "bpm": 90})
        c.check("then it goes along", wait(lambda: (there("grand"), there("bpm")) == (40, 90), 5) is not None)
        along({"master": grand, "bpm": bpm})
        c.check("and back", wait(lambda: (there("grand"), there("bpm")) == (grand, bpm), 5) is not None)
        stage = [-60, 0, 120, 0, 120, 60, -60, 60]
        along({"within": stage})
        c.check("it is told of the stage the two share", wait(lambda: there("within") == stage, 5) is not None)
        along({"within": None})
        c.check("and is on its own rig again", wait(lambda: there("within") is None, 5) is not None)
    finally:
        post(other, "/api/global", {"follow_live": bool(settings.get("follow_live"))})

    me_pref = board.get("global", "hub_preferred")
    try:
        post(other, "/api/global", {"hub_preferred": False})
        board.cmd("global hub_preferred 1")
        t = wait(lambda: alias(me) is True and alias(other) is False, 60)
        c.check(f"preferred → this box holds the alias ({t and round(t)} s)", t is not None)

        board.cmd("global web_enabled 0")  # the holder vanishes from mDNS
        t = wait(lambda: alias(other) is True, 120)
        c.check(f"holder gone → the sibling takes it ({t and round(t)} s, ≤ ~60)", t is not None and t <= 62)
    finally:
        board.cmd("global web_enabled 1")
        board.cmd(f"global hub_preferred {me_pref}")
        post(other, "/api/global", {"hub_preferred": bool(settings.get("hub_preferred"))})
    t = wait(lambda: [alias(me), alias(other)].count(True) == 1, 60)
    c.check(f"back: one holder again ({t and round(t)} s)", t is not None)
    return c.finish()


if __name__ == "__main__":
    sys.exit(main_guard(run))
