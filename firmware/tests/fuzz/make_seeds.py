#!/usr/bin/env python3
"""Regenerates the seed corpora in tests/fuzz/corpus/<target>/ from valid
packets and requests, so the fuzzers start past every magic/opcode check.

    python3 tests/fuzz/make_seeds.py [path/to/pixfrog_api_host]

The API host (built by the tests project) supplies a real /api/backup and
/api/config document for the web seeds; without it those two are skipped.
"""
import hashlib
import json
import os
import socket
import struct
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
FIRMWARE_DIR = os.path.dirname(os.path.dirname(HERE))
SEP = b"\xff\xfe\xfd"  # fuzz_receivers: datagram separator


def art(op, size):
    p = bytearray(size)
    p[0:8] = b"Art-Net\0"
    p[8:10] = struct.pack("<H", op)
    p[11] = 14
    return p


def art_dmx(uni, data, seq=1):
    p = art(0x5000, 18 + len(data))
    p[12] = seq
    p[14:16] = struct.pack("<H", uni)
    p[16:18] = struct.pack(">H", len(data))
    p[18:] = data
    return bytes(p)


def art_nzs(uni, sc, data):
    p = bytearray(art_dmx(uni, data))
    p[8:10] = struct.pack("<H", 0x5100)
    p[13] = sc
    return bytes(p)


def art_address():
    p = art(0x6000, 107)
    p[14:32] = b"stage-left".ljust(18, b"\0")
    p[32:96] = b"PixFrog stage".ljust(64, b"\0")
    p[96:100] = bytes([0x81, 0x82, 0x83, 0x84])
    p[100] = 0x80
    p[106] = 0x04
    return bytes(p)


def art_ipprog(cmd=0x84):
    p = art(0xF800, 34)
    p[14] = cmd
    p[16:20] = bytes([10, 0, 0, 9])
    p[20:24] = bytes([255, 0, 0, 0])
    return bytes(p)


def art_timecode():
    p = art(0x9700, 19)
    p[14:19] = bytes([12, 30, 15, 1, 1])
    return bytes(p)


def art_trigger():
    p = art(0x9900, 530)
    p[14:16] = b"\xff\xff"
    p[16] = 1
    return bytes(p)


def art_command(text, esta=0x7FF0):
    p = art(0x2400, 16) + text.encode("latin-1") + b"\0"
    p[12:16] = struct.pack(">HH", esta, len(p) - 16)
    return bytes(p)


def sacn_data(uni, slots, prio=100, opts=0, sync=0, cid=0, sc=0):
    p = bytearray(126 + len(slots))
    p[1] = 0x10
    p[4:16] = b"ASC-E1.17\0\0\0"
    p[16:18] = struct.pack(">H", 0x7000 | (len(p) - 16))
    p[21] = 0x04
    p[22:38] = bytes((i + cid) & 0xFF for i in range(16))
    p[38:40] = struct.pack(">H", 0x7000 | (len(p) - 38))
    p[43] = 0x02
    p[44:108] = b"console".ljust(64, b"\0")
    p[108] = prio
    p[109:111] = struct.pack(">H", sync)
    p[111] = 1
    p[112] = opts
    p[113:115] = struct.pack(">H", uni)
    p[115:117] = struct.pack(">H", 0x7000 | (len(p) - 115))
    p[117] = 0x02
    p[118] = 0xA1
    p[122] = 0x01
    p[123:125] = struct.pack(">H", 1 + len(slots))
    p[125] = sc
    p[126:] = slots
    return bytes(p)


def sacn_sync(addr):
    p = bytearray(49)
    p[1] = 0x10
    p[4:16] = b"ASC-E1.17\0\0\0"
    p[21] = 0x08
    p[43] = 0x01
    p[45:47] = struct.pack(">H", addr)
    return bytes(p)


def osc_text(s):
    s = s.encode() + b"\0"
    return s + bytes(-len(s) % 4)


def osc(address, *args):
    """One message: ints, floats, texts, True / False / None, (r, g, b) colours."""
    types, data = ",", b""
    for a in args:
        if a is None or isinstance(a, bool):
            types += "N" if a is None else "T" if a else "F"
        elif isinstance(a, int):
            types, data = types + "i", data + struct.pack(">i", a)
        elif isinstance(a, float):
            types, data = types + "f", data + struct.pack(">f", a)
        elif isinstance(a, str):
            types, data = types + "s", data + osc_text(a)
        else:
            types, data = types + "r", data + bytes(a) + b"\xff"
    return osc_text(address) + osc_text(types) + data


def osc_bundle(*packets):
    return b"#bundle\0" + struct.pack(">Q", 1) + b"".join(
        struct.pack(">I", len(p)) + p for p in packets)


def fpp_sync(action, frame, secs, name):
    body = struct.pack("<BBIf", action, 0, frame, secs) + name + b"\0"
    return b"FPPD" + bytes([1]) + struct.pack("<H", len(body)) + body


def fseq(ranges=(), comp=0, blocks=0):
    table = 32 + 8 * blocks
    off = table + 6 * len(ranges)
    h = b"PSEQ" + struct.pack("<HBBHIIBBBBBB", off, 0, 2, 32, 1536, 100, 25, 0, comp, blocks,
                              len(ranges), 0) + bytes(8)
    h += b"".join(struct.pack("<II", i * 10, 900) for i in range(blocks))
    h += b"".join(struct.pack("<IH", s, l) for s, l in ranges)
    return h + bytes(64)


def card(model, pixels=0, strip=0, serial=1):
    """What a card of a RibBit line answers when it is asked who it is (docs/RIBBIT.md)."""
    body = struct.pack("<BBBBBHBBH5s", 0x01, model, 0, 1, 0, pixels, 2, strip, 480, bytes([serial] * 5))
    crc = 0xFFFF
    for byte in body:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    return body + struct.pack("<H", crc)


PARSERS = [
    art_dmx(1, bytes(range(96))), art_dmx(0x7FFF, bytes(512)), art_nzs(2, 0xDD, b"\1\2\3"),
    bytes(art(0x2000, 14)), bytes(art(0x5200, 14)), art_address(), art_ipprog(),
    art_ipprog(0x00), art_timecode(), art_trigger(),
    art_command('Show={"scene":"Fire"}&sHOW=&Other&=&'),
    art_command("SwoutText=Playback&SwinText=Record&", 0xFFFF),
    sacn_data(1, bytes(range(170))), sacn_data(63999, bytes(512), opts=0x40),
    sacn_data(3, b"\5" * 24, sync=7), sacn_sync(7),
    fpp_sync(0, 0, 0.0, b"show.fseq"), fpp_sync(2, 1234, 30.85, b"show.fseq"),
    fpp_sync(1, 0, 0.0, b"x" * 80),
    osc("/pixfrog/color/1", (255, 40, 0)), osc("/a/{b,c}/[1-3]*", 1, 0.5, "x", True, None),
    osc_text("/x") + osc_text(",hdbt[ii]") + struct.pack(">qdI", 7, 0.5, 3) + bytes(20),
    osc_bundle(osc("/pixfrog/beat"), osc_bundle(osc("/pixfrog/bpm", 128.0))),
    fseq(), fseq([(0, 510), (1024, 96)]), fseq(comp=1, blocks=3),
    b"\1\0" + card(1, 120, 0x14), card(4) + b"".join(card(1, 120, 0x14, n) for n in range(9)) + card(1),
]

RECEIVERS = [
    b"\0" + art_dmx(1, bytes(range(200))),
    b"\0" + art_dmx(1, b"\x10" * 512) + SEP + art_dmx(2, b"\x20" * 88) + SEP + bytes(art(0x5200, 14)),
    b"\0" + art_dmx(1, b"\x10" * 30, 1) + SEP + art_dmx(1, b"\x90" * 30, 2),
    b"\2" + art_dmx(1, b"\x40" * 60) + SEP + art_dmx(1, b"\x01" * 60),  # other source: merge
    b"\0" + bytes(art(0x2000, 14)) + SEP + art_address() + SEP + art_ipprog(),
    b"\0" + art_nzs(1, 0xDD, b"\7" * 10) + SEP + art_timecode() + SEP + art_trigger(),
    b"\2" + art_command('Show={"scene":"Fire"}&Show={"triggers":{"Strobe":"release"}}&') + SEP + art_command('Show={}'),
    b"\1" + sacn_data(1, bytes(range(170))),
    b"\1" + sacn_data(1, b"\x11" * 510, prio=100) + SEP + sacn_data(1, b"\x22" * 510, prio=150, cid=9),
    b"\1" + sacn_data(1, b"\5" * 60, sync=7) + SEP + sacn_data(2, b"\6" * 60, sync=7) + SEP +
    sacn_sync(7),
    b"\1" + sacn_data(1, b"\1" * 9, opts=0x40),  # stream terminated
    b"\1" + sacn_data(4, b"\3" * 30, sc=0xDD),
    # OSC: the show, its colours and its rhythm.
    b"\x08" + osc("/pixfrog/scene", 1) + SEP + osc("/pixfrog/color/2", (0, 80, 255)),
    b"\x08" + osc_bundle(osc("/pixfrog/colors", "#ff0000", "#00ff00"), osc("/pixfrog/beat")),
    b"\x08" + osc("/pixfrog/layer/[1-2]/color/*/r", 0.5) + SEP + osc("/pixfrog/effect", "Chase"),
    b"\x08" + osc("/pixfrog/group/*/master", 0.25) + SEP + osc("/pixfrog/release"),
    b"\x08" + osc("/pixfrog/bpm/20/500", 0.225) + SEP + osc("/pixfrog/tap") + SEP + osc("/pixfrog/tap"),
    b"\x08" + osc("/pixfrog/trigger/1", 1) + SEP + osc("/pixfrog/trigger/Strobe", 0) + SEP +
    osc("/pixfrog/layer/2/level", 0.5),
    b"\x08" + osc("/pixfrog/fseq/play", "show") + SEP + osc("/pixfrog/fseq/stop"),
    b"\x08" + osc("/pixfrog/blackout", "toggle") + SEP + osc("/pixfrog/strobe", 5.0) + SEP +
    osc("/pixfrog/across", "sweep") + SEP + osc("/pixfrog/wave", "sin") + SEP + osc("/pixfrog/freeze"),
    # Fixture control (full preset at address 400 of universe 1).
    b"\0" + art_dmx(1, bytes(399) + bytes([0x80, 0, 0, 12, 16, 60, 5, 120, 255, 0, 0, 0, 0, 255,
                                            20, 16])),
    b"\1" + sacn_data(1, bytes(399) + bytes([255, 255, 200, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                              0])),
]

CONSOLE = """status
version
stats
chstat
ch 0
ch 0 protocol WS2815
ch 0 pixels 300
ch 0 universe 1
ch 2 order GRB
ch 2 clock_hz 100
ch 2 wb ff8000
ch 2 gaps 1:1,50:2
ch 2 gaps -
global
global refresh_hz 45
global failsafe_color 112233
global ip 10.0.0.9
global short_name stage-left
global web_password hunter2
global sacn_enabled 1
global osc_enabled 1
global osc_port 9000
global priority osc,dmx,pixels
global fpp_remote 1
global follow_live 1
dmxw 1 1 aabbcc
dmxr 1 1 3
pixr 0 0 3
identify 3 5
autopatch 0
cal 1
scene
scene add Extra
scene del 1
scene move 0 1
scene name 0 Renamed
scene play 0
scene stop
scene part 0 g1 2 chain
scene part 0 all 99
scene clear 0
fx
fx add Extra
fx set 0 blobs 005aff,ff008c 40 4
fx set 0 solid ff0000,00ff00,0000ff,ffffff,000000 0 0
fx name 0 Renamed
fx phaser 0 sin 20 16 128 30 reverse
fx phaser 0 none
fx invert 0 1
fx matricks 0 3 4 2
profile
profile add Bars
profile slots 0 dimmer+fine,red:1,none,bank,wings
profile preset 1 rgb_fx
profile name 0 Renamed
profile del 0
ch 1 fixtures 1:20,21:20,41:20
fix 1 2 profile 2
fix 1 all
fix 1 all brightness 128
fix 1 3 wb ffd0a0
fix 1 3 grouping 4
fix 1 1 reversed 1
fix 1 all white add
ch 1 packing fixture
ch 1
ch 1 pixel_map 1
ch 1 fix_universe 9
ch 1 fix_dmx 500
ch 1
ch 1 fixture_ctl 0
ch 1 pixel_map 0
autopatch 0 compact fix 40
ch 1 fixtures -
fx move 0 1
fx del 8
fseq list
fseq play show.fseq
fseq seek 5000
fseq stop
loglevel warn
rollback ack
factory-reset
reboot
show
show master 40 g0
show blackout toggle
show strobe 12 g1
show layer 2 128 add
show fade 1500
ctrl
ctrl preset full
ctrl enable 1
ctrl universe 77
ctrl address 500
ctrl add scene g0
ctrl add bank all layer=2
ctrl add ph_wave
ctrl add trigger index=4
ctrl add layer layer=1
ctrl set 0 master all fine
ctrl del 1
scene play 1 g0
scene play 1 layer=2
scene stop 1
scene part 0 all 1 mirror rev
scene part 0 g0 1 step rev layer=2 pal=12
scene part 0 g0 same pal=3 across=radar
scene part 0 g99 1 pal=99
trigger
trigger press 0
trigger release 0
trigger off 1
palette
palette add Extra
palette set 0 ff0000,00ff00,0000ff,ffffff
palette name 0 Renamed
palette move 0 1
palette del 1
ctrl add palette g0
ctrl add bank g0
ctrl add direction g1
fx envelope 1 64 128
ctrl add ph_attack all
ctrl add ph_decay g0
show master 40
show tempo 128
show freeze 1
show look effect steady all
show look effect 3 g0
show look palette 12
show look colors ff0000,0000ff,00ff00 g1 layer=3
show look wave ramp_up g15
show look mode mirror
show look speed off
show look clear
scene store Tonight
scene part 0 all black layer=3""".splitlines()

# fuzz_web_api: byte 0 = route index (kRoutes order), byte 1 = wildcard index.
ROUTES = ["/api/config", "/api/global", "/api/channel", "/api/restore", "/api/scene",
          "DEL /api/scene", "/api/scenes/add", "/api/scenes/move", "/api/scenes/stop",
          "/api/rollback/ack", "/api/autopatch", "/api/fseq/play", "/api/fseq/stop",
          "/api/loglevel", "/api/ota", "GET /api/config", "GET /api/status", "GET /api/backup",
          "GET /api/fseq/files", "GET /api/logs", "/api/show", "/api/control",
          "GET /api/control/fixture", "/api/effect", "/api/effects/add", "/api/effects/move",
          "/api/groups", "/api/profiles", "GET /api/profile/2/fixture",
          "/api/stage", "/api/palette", "/api/palettes/add", "/api/palettes/move", "/api/midi",
          "SHOW", "/api/trigger", "/api/triggers/add", "/api/triggers/move", "/api/live/layout"]
R = {r: i for i, r in enumerate(ROUTES)}
WEB = [
    (R["/api/global"], 0, '{"refresh_hz":45,"short_name":"rig-a"}'),
    (R["/api/global"], 0, '{"web_enabled":true,"sacn_enabled":true,"web_password":"pa55"}'),
    (R["/api/global"], 0, '{"failsafe_mode":2,"failsafe_color":[1,2,3]}'),
    (R["/api/channel"], 2, '{"fixtures":[{"first":1,"count":321}],"protocol":"WS2812B"}'),
    (R["/api/channel"], 3, '{"protocol":"APA102","fixtures":[{"first":1,"count":81}],"gaps":[[5,1],[40,3]]}'),
    (R["/api/channel"], 0x80, '{"fixtures":[{"first":1,"count":500,"brightness":200,"wb":"#ffd0a0"},'
                              '{"first":501,"count":499,"reversed":true,"grouping":3,"white":"add"}],'
                              '"color_order":"GRBW","protocol":"SK6812"}'),
    (R["/api/scene"], 0, '{"name":"Zones","parts":[{"effect":3,"fixture_mode":"chain"},'
                         '{"group":1,"layer":2,"effect":"same","palette":4}],"layers":[{},{},'
                         '{"blend":"add","level":60}]}'),
    (R["DEL /api/scene"], 1, ""),
    (R["/api/scenes/add"], 0, '{"name":"Web","parts":[{"group":-1,"effect":3}]}'),
    (R["/api/effect"], 3, '{"name":"Blobs","generator":3,"speed":40,"param":4,'
                          '"colors":["#005aff","#ff008c"]}'),
    (R["/api/effects/add"], 0, '{"name":"Web","generator":8,"colors":["#ff0000"]}'),
    (R["/api/effect"], 1, '{"phaser":{"wave":"bump","rate":40,"spread":8,"width":200,"low":12,'
                          '"reverse":true},"invert":true,'
                          '"matricks":{"block":3,"groups":4,"wings":2}}'),
    (R["/api/effects/move"], 0, '{"from":3,"to":0}'),
    (R["/api/groups"], 0, '{"groups":[{"name":"Top","members":[[0,0],[1,0]]}]}'),
    (R["/api/profiles"], 0, '{"profiles":[{"preset":"rgb_fx","name":"Bars"},{"name":"Spots","slots":['
                            '{"fn":"dimmer","fine":true},{"fn":"red","index":1},{"fn":"bank"}]}]}'),
    (R["GET /api/profile/2/fixture"], 0, ""),
    (R["/api/channel"], 1, '{"protocol":"WS2815","pixel_map":false,"fixture_ctl":true,'
                           '"dmx_start":500,"fixtures":[{"first":1,"count":20,"profile":2},'
                           '{"first":21,"count":20,"reversed":true,"profile":3}]}'),
    (R["/api/channel"], 1, '{"pixel_map":true,"fixture_ctl":true,"packing":"colour",'
                           '"fix_universe":9,"fix_dmx_start":500}'),
    (R["/api/channel"], 2, '{"pixel_map":false,"fixture_ctl":false}'),
    (R["/api/restore"], 0, '{"backup_version":4,"channels":[{"protocol":"WS2815","pixel_count":40,'
                           '"fixtures":[{"first":1,"count":20,"reversed":1,"profile":2},'
                           '{"first":21,"count":20}]},{"fixtures":[[1,20]]}]}'),
    (R["/api/scenes/move"], 0, '{"from":3,"to":0}'),
    (R["/api/scenes/stop"], 0, "{}"),
    (R["/api/rollback/ack"], 0, "{}"),
    (R["/api/autopatch"], 0, '{"base":0}'),
    (R["/api/fseq/play"], 0, '{"filename":"show.fseq"}'),
    (R["/api/loglevel"], 0, '{"level":"warn"}'),
    (R["/api/ota"], 0xC0, "\xe9" + "\0" * 300),
    # First fuzzer find: out-of-range numbers were cast before the range check.
    (R["/api/channel"], 1, '{"gamma_x10":-5,"fixtures":[{"first":1,"count":1e40,"grouping":-1}]}'),
    (R["/api/global"], 0, '{"refresh_hz":-60,"home_timeout_s":1e300}'),
    (R["/api/show"], 0, '{"groups":[0],"master":40,"blackout":"toggle","strobe_hz":5}'),
    (R["/api/control"], 0, '{"preset":"full","enabled":true,"universe":77,"address":9}'),
    (R["/api/control"], 0, '{"slots":[{"fn":"scene","group":1},{"fn":"master","fine":true},'
                           '{"fn":"trigger","index":3},{"fn":"layer","layer":2},'
                           '{"fn":"red","index":2},{"fn":"none"}]}'),
    (R["GET /api/control/fixture"], 0, ""),
    (R["/api/global"], 0, '{"scene_fade_ms":2500}'),
    # Scenes on fixture groups: a part on one, in a palette, control channels at one.
    (R["/api/scene"], 0, '{"parts":[{"group":0,"effect":2,"palette":12,"fixture_mode":"mirror",'
                         '"reverse":true},{"group":-1,"effect":-3,"palette":-1}]}'),
    (R["/api/scene"], 1, "{}"),
    (R["/api/control"], 0, '{"slots":[{"fn":"bank","group":0},{"fn":"direction","group":1},'
                           '{"fn":"fixmode","layer":3}]}'),
    (R["/api/palette"], 1, '{"name":"Sea","colors":["#0014a0",[0,110,255],"#00ffbe"]}'),
    (R["/api/palettes/add"], 0, '{"name":"Web","colors":["#ff0000"]}'),
    (R["/api/palettes/move"], 0, '{"from":3,"to":0}'),
    (R["/api/restore"], 0, '{"backup_version":4,"palettes":[{"name":"One","colors":["#112233"]}],'
                           '"scenes":[{"name":"P","parts":[{"effect":0,"palette":0}]}]}'),
    (R["/api/effect"], 1, '{"phaser":{"wave":"pwm","width":100,"attack":64,"decay":255}}'),
    (R["/api/stage"], 0, '{"stage":[[0,0,"path",0,0,60,0,0],[0,-1,"path",1,0,0,12.5,-3,40,0],'
                         '[2,3,"ring",1,120,34,120,11.25],[7,31,"grid",138,-8,0,8,0,-8,12]]}'),
    (R["/api/midi"], 0, '{"midi":["note:9:36 trigger:3","cc:0:7 level@all","bend:3 level@g1",'
                        '"apc:116 effect:-1","apc:115 palette:own@g2","key:44 beat","key:6 wave:sin"]}'),
    # The live controls: a ride, a scene on groups, a trigger held then let go, the
    # levels and the clock of the box; what plays stored as a scene.
    (R["/api/show"], 0, '{"all":true,"groups":1,"layer":2,"set":{"effect":-1,"palette":4,"speed":200,'
                        '"wave":"pwm","mode":"mirror","reverse":true},"now":true}'),
    (R["/api/show"], 0, '{"set":{"colors":["#ff0000","#0000ff"],"generator":4,"param":null}}'),
    (R["/api/show"], 0, '{"set":{"slots":[null,"#00ff80"]}}'),
    (R["/api/global"], 0, '{"osc_enabled":true,"osc_port":7001,"priority":"pixels,osc,dmx"}'),
    (R["/api/show"], 0, '{"groups":1,"scene":2,"fade_ms":800}'),
    (R["/api/show"], 0, '{"triggers":{"0":"press","Strobe":"keep","7":"on"},"strobe_hz":12.5}'),
    (R["/api/show"], 0, '{"triggers":{"0":"release","7":"off"},"scene":null,"clear":true}'),
    (R["/api/show"], 0, '{"layer":3,"level":40,"blend":"mask"}'),
    (R["/api/show"], 0, '{"groups":3,"master":55.5,"blackout":true,"strobe_hz":3}'),
    (R["/api/show"], 0, '{"bpm":128.5,"beat":true,"freeze":"toggle","fade_ms":null}'),
    (R["/api/scenes/add"], 0, '{"name":"Tonight","from":"live"}'),
    # The other boxes: what one is told (names, colours, the time), and what
    # this one passes on.
    (R["SHOW"], 0, '{"scene":"fire","groups":["Bars",2,"nowhere"],"clear":true,"fade_ms":0,'
                   '"clock":[123456,4096]}'),
    (R["SHOW"], 0, '{"stop":"Rainbow","groups":3,"set":{"effect":"Blobs","colors":["#ff0000"]}}'),
    (R["SHOW"], 0, '{"triggers":{"Blinder":"press"},"set":{"effect":"No such"},"blackout":"toggle"}'),
    (R["/api/trigger"], 0, '{"name":"Strobe","mode":"toggle","groups":[0,2],"effect":-1,"palette":3,'
                           '"strobe_hz":12.5,"blend":"add","level":80,"fade_in":50,"fade_out":400}'),
    (R["/api/triggers/add"], 0, '{"name":"Sweep","mode":"once","effect":1,"fixture_mode":"step",'
                                '"reverse":true,"length":1500,"across":"sweep","turn":90}'),
    (R["/api/trigger"], 2, '{"scene":1,"mode":"held"}'),
    (R["/api/triggers/move"], 0, '{"from":3,"to":0}'),
    (R["/api/live/layout"], 0, '{"live_layout":{"view":"full","blocks":[["stage",6],["x",3]]}}'),
    (R["/api/show"], 0, '{"scene":2,"boxes":[{"ip":"10.0.0.7","show":{"scene":"Rainbow & co",'
                        '"groups":["Bars"]}},{"ip":"10.0.0.8"}]}'),
    (R["/api/show"], 0, '{"stop":2,"groups":[0,"Bars"],"boxes":[{"ip":"224.0.0.1","show":{}}]}'),
]


def fetch_docs(host_bin):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    proc = subprocess.Popen([host_bin, "--port", str(port)], stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                get = lambda p: urllib.request.urlopen(f"http://127.0.0.1:{port}{p}",
                                                       timeout=1).read().decode()
                return get("/api/backup"), get("/api/config")
            except OSError:
                time.sleep(0.05)
    finally:
        proc.terminate()
        proc.wait()
    return None


def write(target, blobs):
    d = os.path.join(HERE, "corpus", target)
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        os.remove(os.path.join(d, f))
    for b in blobs:
        b = b.encode("latin-1") if isinstance(b, str) else b
        with open(os.path.join(d, hashlib.sha1(b).hexdigest()[:16]), "wb") as f:
            f.write(b)
    print(f"{target}: {len(blobs)} seeds")


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        FIRMWARE_DIR, "build", "tests", "harness", "pixfrog_api_host")
    web = [bytes([r, i]) + body.encode("latin-1") for r, i, body in WEB]
    docs = fetch_docs(host) if os.path.exists(host) else None
    if docs:
        backup, config = docs
        web += [bytes([R["/api/restore"], 0]) + backup.encode(),
                bytes([R["/api/config"], 0]) + config.encode()]
        json.loads(backup)
    else:
        print(f"(no {host}: backup/config seeds skipped)")
    write("fuzz_parsers", PARSERS)
    write("fuzz_receivers", RECEIVERS)
    write("fuzz_console", [line.encode() for line in CONSOLE])
    write("fuzz_web_api", web)


if __name__ == "__main__":
    main()
