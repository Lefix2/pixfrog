# pixfrog shield V2 — 8 isolated outputs, TTL or RS-485, and a DMX512 input

**Status: study. Schematic, and a four-layer board placed and routed by
script, clean at the KiCad DRC; nothing built, nothing measured.**

The V2 shield plugs on the same 2×20 header of the ESP32-P4 Module DEV-KIT as
the [V1 shield](../../V1/pixfrog_shield/README.md). Each of its eight outputs
can be, by software and output by output:

- **TTL**, as on V1: DATA and CLOCK at 5 V, for a strip or a satellite plugged
  straight on the output;
- **RS-485**, half duplex, for the lilypad boards of the LED bars: the same
  pair carries the frames out and the replies back. This link is called
  **RibBit**.

It adds a **DMX512 input**, so that a standard console can drive the controller
without Ethernet.

## One output

| Block | Parts | Role |
|---|---|---|
| Isolation | B0505S-1WR3 DC/DC · CA-IS3741LW isolator (3 channels out, 1 back, outputs low when unpowered) | Each output has its own isolated 5 V and its own ground: nothing of the line side is tied to the controller |
| Line drivers | 2× THVD2450 (±70 V bus fault, 50 Mbit/s) | The only parts on the cable. The top one (on the sheet) drives DATA in TTL, by its A output, and is disabled in RS-485. The bottom one drives CLOCK in TTL, by its A output, and is the half-duplex transceiver of the pair in RS-485, receiver always on |
| TTL / RS-485 selector | TLP172AM photo relay (60 V) · EL357N optocoupler · 74LVC1G04 | The relay puts the B output of the bottom transceiver on pin 2 in RS-485. It is open in TTL, where that output carries CLOCK inverted. The optocoupler enables the top transceiver in TTL |
| Driver enable | 74LVC1G332 | The bottom transceiver transmits in TTL, and in RS-485 while TXEN1 or TXEN2 is high |
| Series resistors | 2× 0 Ω | Room for damping trials, see the checks below |
| Connector | JST-XH 3, numbered as the XLR it goes to | 1 = isolated common · 2 = DATA or D− · 3 = CLOCK or D+ |

The table gives no references: the sheet is used eight times and each use has
its own numbers.

### 48 V on an output

The bars are fed with 48 V on the same cable as their data, so an output must
survive that supply on either wire, for as long as it stays. Nothing but the
two transceivers and the open relay faces the cable, and no part of the output
needs a clamp or a fuse:

- the THVD2450 stands ±70 V DC on A and B (absolute maximum, with no
  condition on its supply). It limits its output current to 250 mA, folds back
  under 5 mA when the fault is above 25 V, and shuts down if it overheats
  (datasheet §8.3.3);
- the open relay sees 48 V for a +48 V fault and 53 V for a −48 V one, for
  60 V rated;
- there is no TVS: an SM712 or an SD05 would conduct on 48 V and burn. The
  transceiver carries its own ESD protection (±12 kV IEC 61000-4-2 contact);
- there is no series resistor of real value: on a short to a rail between 5 V
  and 24 V the transceiver does not fold back, and 250 mA would overheat a
  33 Ω in a 0603 package.

In TTL a 5 V device at the end of the line sees 0 V and the isolated 5 V: the
transceiver swings rail to rail with no load (about 13 Ω of output resistance
on the curve of the datasheet, edges of 5 to 7 ns).

### Polarity

In TTL pin 2 carries DATA and pin 3 CLOCK, as on every pixfrog board. In
RS-485 the pair is in the order of DMX512 (ANSI E1.11): **D− on pin 2, D+ on
pin 3**. The two hold together, with nothing inverted, because the pair is
not driven by the DATA transceiver but by the CLOCK one: its A output is on
pin 3 already, and the relay brings its B output to pin 2, which the DATA
transceiver has released.

- **DMX512 output**: TX as it comes, on the pins of the standard;
- **RibBit**: the same polarity. A line that nobody drives is read as idle at
  both ends (the fail-safe of the THVD2450 receiver), which an inversion in
  the firmware would have turned into a break.

The nets of the two wires are named after the pair: `DRV_DM`, `LINE_DM` for
pin 2 (DATA or D−), `DRV_DP`, `LINE_DP` for pin 3 (CLOCK or D+).

The DMX512 input, which has no TTL mode, is wired to the same standard.

### Modes

The block has five pins: D, C, RS485, TXEN1 and TXEN2. Two bits of the I2C
expander U1 (0x20) set an output:

| RS485_n | TXEN1_n | Output n |
|---|---|---|
| 0 | x | TTL (state at reset: the expander pins are inputs, pulled down) |
| 1 | 0 | RS-485, transmits while TXEN2 is high, listens otherwise (RibBit) |
| 1 | 1 | RS-485, always transmits (DMX512 output) |

The two transmit enables are ORed in the block, and the root sheet says what
drives each:

- **TXEN2** is GPIO1, common to the eight outputs. It times the turn-round of
  the RibBit link (transmit, then listen for the reply), which an I2C write
  cannot do: all RibBit outputs transmit together and listen together.
- **TXEN1_n** is one expander bit per output, set once. It lets a DMX512
  output, which never listens, keep transmitting while the RibBit outputs
  listen. Without it the two could not be mixed on one shield.

No output can be set to listen only: a console goes on the DMX512 input.

In RS-485 the frames leave on the CLOCK line of the output (C_n), since the
CLOCK transceiver is the one on the pair, and the reply of the line comes back
on its DATA line (D_n): the eight replies can be read at once, there is no
multiplexer.

## DMX512 input

`dmx_in.kicad_sch`: the same isolated front end, receive only (driver disabled
by wiring), 120 Ω termination behind a solder jumper, JST-XH 3 numbered as the
XLR of the standard (1 = isolated common, 2 = Data−, 3 = Data+). Data arrives
on GPIO20. This port keeps an SM712: it is not made to survive 48 V.

## GPIO budget — can everything work together?

The header brings out 28 GPIOs. Seven are not free: 7 and 8 (I2C, shared with
the codec of the devkit), 37 and 38 (UART0, flashing and console), 45 (switches
the microSD supply), 53 (enables the speaker amplifier through R52 of the
devkit) and 36 (boot strap, must be high at reset).

That leaves 21 GPIOs for 21 needs, so **yes: display, I2C, eight outputs in
either mode, the DMX512 input and the speaker fit together, with an unmodified
devkit** — provided the display gives up two lines to the second expander and
the backlight stays on GPIO36 with its pull-up:

| Function | GPIO | J1 pin | Note |
|---|---|---|---|
| Output 1: DATA / RX · CLOCK / TX | 2 · 3 | 21 · 19 | as V1 in TTL; in RS-485 the frames on the second, the replies on the first |
| Output 2 | 4 · 5 | 18 · 16 | as V1 |
| Output 3 | 22 · 23 | 12 · 7 | as V1 |
| Output 4 | 24 · 25 | 27 · 28 | as V1 |
| Output 5 | 26 · 46 | 31 · 36 | as V1 |
| Output 6 | 32 · 33 | 26 · 29 | as V1 |
| Output 7 | 47 · 48 | 37 · 33 | as V1 |
| Output 8 | 54 · 27 | 32 · 38 | V1 had 53 · 54: GPIO53 goes back to the amplifier |
| TXEN2 (transmit / listen, common to the RS-485 outputs) | 1 | 22 | 10 kΩ to ground: silent from reset. Was the status LED |
| DMX512 input | 20 | 13 | was the chip select of the display |
| Display clock, data, DC | 0 · 6 · 21 | 23 · 15 · 11 | as V1 |
| Display reset, chip select | U2 P00, P01 | — | on the expander: both only move at start-up |
| Backlight | 36 | 24 | as V1.1: straight to the BL input of the display, R3 pulls GPIO36 up |
| Status LED, 8 spare lines (J15) | U2 P02, P10–P17 | — | on the expander |
| Hardware version | U2 P04–P07 | — | strapped on the board through RN9 (4 × 10 kΩ): P04, P05, P06 to ground, P07 to 3.3 V, read as 1000. The firmware leaves these four pins as inputs; driving one by mistake does no harm |
| Speaker amplifier | 53 | 35 (not connected) | the firmware drives it; R52 of the devkit stays |

What this buys compared with V1:

- **Flashing without the hand-soldered resistor**: the pull-up that holds
  GPIO36 high at reset is on the board (R3), as R33 on the V1.1 shield. The
  backlight is wired as on V1.1, PWM active high: nothing changes in the
  firmware.
- **The speaker without removing R52**: no output uses GPIO53 any more.
- **I2C with real pull-ups** (2.2 kΩ), for the codec, the encoder and the two
  expanders. One JST-SH 4 socket carries the bus, J14 (vertical, for the
  encoder): 1 GND · 2 3V3 · 3 SDA · 4 SCL.

What it costs: no GPIO is left. The eight clock lines are what fills the
budget; they are needed by clocked strips in TTL and they carry the frames in
RS-485, where the data lines are the return.

This differs from the pin plan of the product page (outputs on GPIO 2, 3, 4, 5,
22, 23, 24, 25, DE on 33, return through a multiplexer on 26 and 46–48,
backlight on 32): that plan has no clock line, so no clocked strip in TTL. **To
be validated before the firmware board file is written.**

## Board — four layers, placed and routed

`pixfrog_shield_v2.kicad_pcb` is written by two scripts and by nothing else:
`gen/layout_v2.py` (outline, stack, rules, the 232 parts placed) then
`gen/route_v2.py` (every track, via and zone). 88.5 × 73.5 mm, four copper
layers. A change of the schematic is followed by running the two scripts
again, not by moving tracks.

![Component side](render_top.png)
![Solder side](render_bottom.png)
![Copper of the four layers](render_copper.png)

### Placement

What does not move from the V1 shield: the left and right edges, the four
screws, the 2×20 socket. The top edge is 8.5 mm higher, the bottom edge is
where it was, and the notch of V1 is filled.

- **Outputs**: between the two rows of screws, two columns of four around a
  field of eight JST-XH. Left column CH8 to CH5, right column CH4 to CH1, top
  to bottom.
- **One output** is an island 6.2 mm deep along a barrier line, the logic on
  the other side. DC/DC, isolator, optocoupler and relay straddle the line, in
  that order towards the connector. Two outputs face each other across a
  shared band of logic 12.2 mm wide; their gates sit in that band, between the
  connectors.
- **Corridor**: every band of logic opens on a corridor 5 mm wide that runs
  along the 2×20 socket. All the logic of the board goes through it, so
  whatever can stay out of it does: the supplies go round it, and each group
  of parts sits at the end of the corridor its lines come from.
- **Top band**: DMX512 input on the left. On the edge, the header of the spare
  lines (J15, AUX) and the display connector (J13). Under them the two
  expanders: U2 with the four version straps (RN9) on its back, then U1 with
  the pull-down arrays of its sixteen mode lines, which leave for the
  corridor. Then the status LED and the encoder socket (J14, vertical) with
  the I2C pull-ups on its back.
- **Bottom band**: 5 V input (J10) and its capacitors; next to the foot of the
  corridor, the pull-down arrays of the DATA and CLOCK lines and the pull-down
  of TXEN2.
- **Two sides**: 98 parts on the component side, 134 on the solder side. The
  solder side carries the 2×20 socket, the 17 transceivers (SOIC-8, 1.75 mm
  high), one SOT-23, one resistor array and the capacitors and resistors; the
  two 0 Ω of each output and the termination jumper stay on the component
  side, where they can be reached.

The islands are drawn on the comments layer. The script checks that nothing
overlaps, that nothing leaves the board or sits under a screw head, that
nothing with pins sits above the 2×2 header of the devkit, and that every pad
is on the side of the barrier its net belongs to.

### Stack and rules

| Layer | Use |
|---|---|
| F.Cu | parts, signals |
| In1.Cu | ground: one plane for the logic, one under each island for its isolated ground |
| In2.Cu | supplies of the logic (5 V, 3.3 V) and its long runs, ground filled around them; under each island, its isolated 5 V |
| B.Cu | parts, signals |

- Tracks and clearances of 0.15 mm, vias of 0.45 mm drilled at 0.2 mm,
  0.25 mm from a hole to other copper, 0.5 mm from copper to the board edge.
  To be compared with what the board house asks for four layers.
- **Ten isolation domains**: the logic, and the isolated side of each port.
  Each is a net class (`Default`, `ISO_CH1` … `ISO_CH8`, `ISO_DMX_IN`, in the
  `.kicad_pro`), and `pixfrog_shield_v2.kicad_dru` keeps copper of two classes
  1 mm apart on every layer: tracks, vias, pads and planes. The closest pads
  of two domains are pins 2 and 3 of a DC/DC, 1.04 mm apart.
- **Screws**: bare holes, and no copper under a screw head on the two outer
  layers (3.3 mm radius). A screw is at the potential of the enclosure, which
  is earthed; nothing of the board touches it.

### Copper

- **Supplies of the logic, drawn by coordinates.** 5 V: from pins 2 and 4 of
  the socket down its east side on three layers, to a 1.4 mm trunk on In2 that
  goes to the 5 V input (the way of the devkit's own current); from that trunk
  up the west side of the corridor, then one line per row of outputs through
  pin 2 of its two DC/DC; and round the screw H2 to the DC/DC of the DMX512
  input. 3.3 V: from pin 1 round H2 to a line along the top band; from pin 17
  across the corridor to a lane against the 5 V one, and from it a line along
  the middle of each band of logic. Nothing of the supplies goes through the
  mouth of the corridor, next to H2: it is the narrowest place of the board.
  The two lanes of the corridor are on In2, against its west side and against
  each other: no via can be put above them, so they are kept narrow.
- **Each DC/DC** has its two capacitors and its minimum load tied to its pins
  by short tracks of 0.5 mm.
- **Everything else is routed by `gen/gridroute4.py`**, a maze router on a
  0.15 mm grid: the signals, the short tracks from each pad to the supply
  lines, and a via from each ground or isolated-supply pad to its plane.
  5071 tracks and 508 vias. The nets negotiate their place: each is routed
  again and again by the cheapest way, where passing too close to another
  net is allowed but has a price that goes up round after round, until no two
  routes are within clearance (36 rounds here). Two nets that go on clashing
  pay more and more for each other's ground, so that one of them ends up
  going somewhere else instead of crossing the other a little further along.
  The router keeps the clearance of the board, the larger one that a
  footprint asks around its own pads (0.2 mm for the optocouplers), and the
  hole clearance between two vias of one net. Where a way ends in the copper
  of a wider line, or where two ways of a net meet half a grid step apart,
  its last segment joins nothing more and KiCad reports one as a dangling
  end: `drop_stubs` takes them out (681).
- **Planes**: on In1 the ground of the logic and the isolated ground of each
  island; on In2 the isolated 5 V of each island and, around the tracks of
  the logic, ground again. That last fill is tied to the plane of In1 by the
  vias of the ground pads, not by the through-hole pins.

### Checked against the devkit (Fusion, "Assembly V2")

- **Height under the board.** The solder side faces the devkit. There are at
  least 3.65 mm between the transceivers of the shield and the DISPLAY and
  CAM connectors of the devkit that sit under them.
- **2×2 pin header of the devkit.** Its pins end 2.7 mm under the shield, at
  board x 139.4 to 144.5, y 108.9 to 114. The 5 V input sat above it with
  0.86 mm to spare: it was moved 3 mm east, and the placement script now
  refuses a through-hole part or a part of the solder side above that header.
- **Not checked**: the assembly has no enclosure, so the room above the old
  top edge (8.5 mm) is unknown. The shield in the assembly is an earlier
  placement (it still has the second I2C socket): export the routed board to
  STEP and look again.
- The lower left of the board (30 × 7 mm) is free.

## Assembly files for JLCPCB

The production files (gerbers, BOM, positions) come from the Fabrication
Toolkit plugin of KiCad; it writes them in `production/`, which is not kept
here. The plugin reads two fields of the symbols, copied onto the footprints:
`LCSC PN`, the part, and `FT Rotation Offset`, degrees added to the angle of
the part in the position file. JLCPCB draws some parts in another direction
than KiCad. The plugin knows the usual packages; these had to be told (seen
in the placement viewer of JLCPCB on 2026-11-15, then measured on the
footprints of their library):

| Parts | Offset | Without it |
|---|---|---|
| PS1–PS8, PS91 (B0505S-1WR3, C7465178) | 270 | a quarter turn off, lying across their footprint and over the edge of the board |
| K1, K3 … K15 (TLP172AM, C2152276) | 270 | a quarter turn off, the leads where there is no pad |
| J1 (2×20 socket, C132132) | 270 | a quarter turn off, across the board |
| J15 (1×10 header, C492409) | 270 | a quarter turn off, across the board |
| J10 (B2B-XH-A, C158012), J13 (B8B-XH-A, C157972) | 180 | back to front, the body 1 mm off its outline |

`gen/jlc_check_v2.py` checks it on every pad: it puts each footprint of the
JLCPCB library where the position file says and compares its pads, number by
number, with the pads of the board. With the fields above, the 227 placed
parts sit on their pads (0.16 mm at worst), and every pad is on the pad of
the same number but for two kinds of part that are the same turned half a
turn: the resistor arrays, and J1, a plain socket whose rows JLCPCB numbers
the other way. For D1, pad 1 of the JLCPCB footprint is the cathode and lands
on the cathode pad, towards R8 (the mark of their viewer is on the anode).
The three-pin sockets (B3B-XH-A, C144394) needed nothing.

```sh
# easyeda/: one <LCSC code>.json per part of the BOM, see the head of the script
"$KPY" gen/jlc_check_v2.py pixfrog_shield_v2.kicad_pcb production/positions.csv easyeda
```

The four mounting holes and the solder jumper JP91 have nothing to fit: their
symbols are flagged "exclude from bill of materials", so they are in neither
file. That flag was ticked by hand in the schematic editor (the Konnect tools
place a symbol without it and cannot set it); without it the upload page says
"H1, H2, H3, H4, JP91 designators don't exist in the CPL file".

One message of the upload page is expected: "Multiple lines in the BOM have
been matched to the same part", on J2–J9 and J91. The eight outputs (value
`OUT`) and the DMX512 input (value `DMX_IN`) are the same socket, C144394,
and the plugin writes one line per value.

After a change of field in the schematic, the routed board follows without a
new routing:

```sh
kicad-cli sch export netlist --format kicadxml -o net.xml pixfrog_shield_v2.kicad_sch
"$KPY" gen/fields_v2.py pixfrog_shield_v2.kicad_pcb net.xml scratch/pixfrog_shield_v2.kicad_pcb
python gen/check_v2.py . chk scratch/pixfrog_shield_v2.kicad_pcb     # then copy the board of chk/ over the project's, KiCad closed
```

## Things to check before building the board

- The isolators are drawn with the ADuM1401 symbol of the KiCad library;
  value, footprint and LCSC code are those of the Chipanalog CA-IS3741LW. Its
  pins and its enables (high or open = on) were checked on its datasheet. The
  TI ISO7741FDWR (C485810) has the same pins: dearer and scarcer at JLCPCB.
- The DC/DC converters use the symbol of the Murata CRE1 (SIP-4, same pin
  order as the B0505S-1WR3) and a footprint of the project library,
  `B0505S_SIP4_RoundPads`: round pads of 1.5 mm (pin 1 square) drilled at
  1.0 mm, as the B0505S-1WR3 datasheet asks, where the KiCad footprint of the
  CRE1 drills 0.7 mm and leaves 0.54 mm between primary and secondary. Compare
  it with the datasheet of the part bought.
- 5 V on In2: the trunk from the 5 V input to the socket is 1.4 mm wide and
  carries the devkit and the nine DC/DC; the lane of the corridor is 0.6 mm
  wide and feeds eight of them (0.25 A each at full load, far less in normal
  use). With 17 µm of copper on the inner layers, IPC-2221 gives about
  1.2 A for the trunk and 0.7 A for the lane at 20 °C of rise: ask for 35 µm
  inner copper, or measure what the board really draws.
- The photo relays use the footprint of the Toshiba SO6 4-pin package (TLP175A
  symbol):
  compare with the TLP172AM datasheet. The GAQY212GS (C7435107) is a cheaper
  candidate with its pins at the same places (60 V, 0.6 Ω max and 28 pF on its
  datasheet): to try on the prototype.
- The optocoupler is drawn with the symbol and the SO-4 footprint of the
  LTV-357T. The EL357N datasheet was not read, only its catalogue line (CTR 200
  to 400 % at 5 mA): compare pins and footprint before ordering the board.
- TTL edges: the transceiver is fast and nothing damps it. Look at DATA and
  CLOCK at the end of a long cable. If they ring, the usual cure is a resistor
  at the strip; a value in place of the 0 Ω also works but can overheat on a
  short (see above).
- In TTL the open relay couples the edges of CLOCK inverted into DATA through
  its 20 pF. Estimate: 0.3 V for a few nanoseconds, on the edge where the
  strip reads DATA; check with a clocked strip. A WS281x strip has no clock:
  nothing is coupled.
- A mode change is not instant: the relay takes up to 2 ms and the optocoupler
  has its own delay, so both transceivers can drive pin 2 for a moment. They
  limit their current; set the mode once, before the first frame.
- Short of an output in TTL: the transceiver may take 250 mA, more than the
  200 mA of the DC/DC. Check that the isolated rail drops and comes back
  without harm.
- The B0505S is not regulated: a 330 Ω across its output keeps its minimum load. Measure the
  isolated rail with the output idle; it must stay under 5.5 V.
- Backlight: the display module is taken to have its own switch behind BL
  (seen on the bench: with its supply unplugged, driving BL lights nothing),
  so GPIO36 drives BL directly and the LED current comes from pin 2 of J13.
  `docs/HARDWARE.md` §5.1 still describes a bare LED string fed by the pad:
  to be reconciled with the module actually fitted.
- The display works with its reset and its chip select on the expander, the
  chip select held low for good. To be tried on the bench with the NV3007: if
  the panel needs its chip select to frame each transfer, one GPIO is missing.
- 3.3 V of the devkit: one LED per output is lit at any time, the relay's in
  RS-485 or the optocoupler's in TTL, about 6 mA each, so 50 mA for eight
  outputs, plus the display and its backlight (75 mA typical for the panel).
  Check what the 3.3 V pin of the devkit can give.
- The SM712 of the DMX512 input follows the product page. A 48 V supply held
  on that pair would destroy it (and the 120 Ω termination if its jumper is
  closed): leave it out if that fault must be survived there too.
- In RS-485 the disabled top transceiver stays on the D− wire: one more
  receiver load and a few picofarads on that wire only. Check the edges at
  8 Mbit/s.
- The 74LVC1G332 is a Tech Public copy at JLCPCB (code in the fields).
- Firmware: in RS-485 the frames leave on the CLOCK line of an output and the
  replies come back on its DATA line (the other way round until 2026-11-20,
  when the pair was put in the order of DMX512). Nothing of the RS-485 mode is
  in the firmware sources yet: check that the peripheral that sends the frames
  can be routed to the CLOCK GPIO of each output.

## Files

- `pixfrog_shield_v2.kicad_sch` — header, expanders, display, encoder, supply.
- `channel.kicad_sch` — one output; the root uses it eight times.
- `dmx_in.kicad_sch` — the DMX512 input.
- `pixfrog_shield_v2.kicad_pcb` — the board, placed and routed.
- `pixfrog_shield_v2.kicad_pro` — holds the design rules and the ten net
  classes, written by `gen/layout_v2.py`.
- `pixfrog_shield_v2.kicad_dru` — the 1 mm isolation barrier between classes.
- `fp-lib-table`, `lib/pixfrog_shield_v2.pretty` — the project footprint of
  the DC/DC.
- `render_top.png`, `render_bottom.png`, `render_copper.png` — pictures of the
  board (`kicad-cli pcb render`, `gen/render_v2.py`).

Scripts, in `gen/`. Those that touch a board need the Python that ships with
KiCad 10 (`pcbnew`, numpy, scipy, PIL) and `boardlib.py` of the V1 scripts
(`../../V1/gen`); the others run with any Python 3.

| Script | Python | Role |
|---|---|---|
| `plan_v2.py` | any | The schematic as data (parts, nets, LCSC codes); the sheets were built from it through the Konnect tools |
| `make_footprints.py` | KiCad | Writes the DC/DC footprint of the project library from the KiCad one |
| `geom_v2.py` | — | The geometry the next two share: outline, barrier lines, the rectangle of each isolation domain |
| `layout_v2.py` | KiCad | Outline, four layers, rules, net classes and placement, from the netlist and `empty.kicad_pcb`. It tells the parts apart by value and nets, not by reference |
| `route_v2.py` | KiCad | The copper: supplies by coordinates, the rest by the router, then the zones |
| `gridroute4.py` | KiCad | The router: any number of layers, isolation domains, planes, negotiation between the nets; `drop_stubs` then takes out the segments it left inside another track of their net |
| `fields_v2.py` | KiCad | Copies the fields and the BOM flag of the symbols onto the footprints of the routed board, without moving anything |
| `jlc_check_v2.py` | KiCad | Puts the footprints of the JLCPCB library where the position file says and compares their pads with the board's |
| `check_v2.py` | any | ERC, DRC with refilled zones and schematic parity on a scratch copy of the project, short summary |
| `render_v2.py` | KiCad | Picture of the copper of a board, or of a part of it |

```sh
KPY="C:/Program Files/KiCad/10.0/bin/python.exe"
# placed/ and routed/: two scratch copies of this folder (schematics, .kicad_pro, .kicad_dru, fp-lib-table, lib/)
kicad-cli sch export netlist --format kicadxml -o net.xml pixfrog_shield_v2.kicad_sch
"$KPY" gen/layout_v2.py gen/empty.kicad_pcb net.xml placed/pixfrog_shield_v2.kicad_pcb   # the rules go to placed/pixfrog_shield_v2.kicad_pro
cp placed/pixfrog_shield_v2.kicad_pro routed/
"$KPY" gen/route_v2.py placed/pixfrog_shield_v2.kicad_pcb net.xml routed/pixfrog_shield_v2.kicad_pcb
python gen/check_v2.py routed chk      # then copy the board (zones refilled) and the .kicad_pro of chk/ over the project's
```

The routing takes about 10 minutes and gives the same board at every run.
The KiCad DRC is the judge, not the router's own account.

The schematic is drawn with labels, not wires, and it is raw: labels overlap
around the resistor arrays of the root sheet. The references were numbered by
the tool, not in the order of the outputs (CH1 = J3, CH2 = J9, CH3 = J6,
CH4 = J7, CH5 = J4, CH6 = J8, CH7 = J5, CH8 = J2), and the board carries the
same numbers. To annotate again in KiCad, run the two scripts again
afterwards: they do not rely on the references.

Checks: ERC 0 error, 3 warnings (a power symbol and a local label of the same
name on the same net, on three sheets). Netlist: 232 parts, no net with a
single pin other than the pins left unconnected on purpose, every part with
its LCSC code except the mounting holes and the solder jumper. Board: KiCad
DRC with refilled zones 0 violation, 0 unconnected item, 0 difference with the
schematic; 4483 tracks and 518 vias in all. Checked on 2026-11-20, after the
pair was put in the order of DMX512; two runs from scratch gave the same
board.
