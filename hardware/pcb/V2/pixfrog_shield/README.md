# pixfrog shield V2 — 8 isolated outputs, TTL or RS-485, and a DMX512 input

**Status: study. Schematic, and a four-layer board placed and routed by
script, clean at the KiCad DRC; nothing built, nothing measured.**

The V2 shield plugs on the same 2×20 header of the ESP32-P4 Module DEV-KIT as
the [V1 shield](../../V1/pixfrog_shield/README.md). Each of its eight outputs
can be, by software and output by output:

- **TTL without clock**: DATA at 5 V, for a WS281x strip or a satellite plugged
  straight on the output;
- **TTL with clock**: DATA and CLOCK at 5 V, for APA102, SK9822 or LPD8806
  strips. The clock is common to the eight outputs;
- **RS-485**, half duplex, for the lilypad boards of the LED bars: the same
  pair carries the frames out and the replies back. This link is called
  **RibBit**.

It adds a **DMX512 input**, so that a standard console can drive the controller
without Ethernet.

## One output

| Block | Parts | Role |
|---|---|---|
| Isolation | B0505S-1WR3 DC/DC · CA-IS3741LW isolator (3 channels out, 1 back, outputs low when unpowered) | Each output has its own isolated 5 V and its own ground: nothing of the line side is tied to the controller |
| Line drivers | 2× THVD2450 (±70 V bus fault, 50 Mbit/s) | The only parts on the cable. The top one (on the sheet) drives DATA in TTL, by its B output, and is the half-duplex transceiver of the pair in RS-485, receiver always on. The bottom one drives CLOCK, by its A output, and is on in TTL with clock only |
| Mode selector | TLP172AM photo relay (60 V) · EL357N optocoupler · 74LVC2G04 (first half) | The relay puts the A output of the top transceiver on pin 3 in RS-485. It is open in TTL, where that output carries DATA inverted. The optocoupler, wired between TXEN1 and RS485, enables the bottom transceiver when TXEN1 = 1 and RS485 = 0 |
| Driver enable, return | 74LVC1G332 · 74LVC2G04 (second half) | The top transceiver transmits in TTL, and in RS-485 while TXEN1 or TXEN2 is high. When it does not, the return of the isolator is open |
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

Pin 2 carries DATA in TTL and pin 3 CLOCK, as on every pixfrog board. In
RS-485 the pair is in the order of DMX512 (ANSI E1.11): **D− on pin 2, D+ on
pin 3**. One transceiver drives both modes of the DATA line, so one of them is
inverted, and it is the one where it costs nothing:

- **RS-485**: nothing is inverted. The B output of the DATA transceiver is
  D− on pin 2, its A output reaches pin 3 through the relay. A line that
  nobody drives is read as idle at both ends (the fail-safe of the THVD2450
  receiver), which an inversion in the firmware would have turned into a
  break;
- **TTL**: pin 2 is that same B output, so **DATA is the inverse of D_n**. The
  firmware inverts it back in the GPIO matrix of the ESP32-P4, pin by pin: the
  encoder does not change. The pull-ups on D_n hold pin 2 low from reset.

The nets of the two wires are named after the pair: `DRV_DM`, `LINE_DM` for
pin 2 (DATA or D−), `DRV_DP`, `LINE_DP` for pin 3 (CLOCK or D+).

The DMX512 input, which has no TTL mode, is wired to the same standard.

### Modes

The block has five pins: D, C, RS485, TXEN1 and TXEN2. Two bits of the I2C
expander U1 (0x20) set an output:

| RS485_n | TXEN1_n | Output n | Pin 2 | Pin 3 |
|---|---|---|---|---|
| 0 | 0 | TTL without clock, for WS281x strips (state at reset: the expander pins are inputs, pulled down) | DATA | released |
| 0 | 1 | TTL with clock, for APA102, SK9822, LPD8806 | DATA | CLOCK |
| 1 | 0 | RS-485, transmits while TXEN2 is high, listens otherwise (RibBit) | D− | D+ |
| 1 | 1 | RS-485, always transmits (DMX512 output) | D− | D+ |

- **C is one clock for the eight outputs** (net `CLK`, GPIO46). An output that
  has no clocked strip does not send it: its CLOCK transceiver is off.
- **TXEN2** is GPIO1, common to the eight outputs. It times the turn-round of
  the RibBit link (transmit, then listen for the reply), which an I2C write
  cannot do: all RibBit outputs transmit together and listen together.
- **TXEN1_n** is one expander bit per output, set once. In RS-485 it lets a
  DMX512 output, which never listens, keep transmitting while the RibBit
  outputs listen. In TTL it turns the clock on.

No output can be set to listen only: a console goes on the DMX512 input.

In RS-485 the frames leave on D_n and the reply of the line comes back **on
the same D_n**: the eight replies can be read at once, there is no
multiplexer. The return of the isolator is open only while the output listens
(`RO_EN`), so the two never drive D_n together, and an output cannot read back
what it sends. The firmware has to follow this order:

1. end the frame with the line idle (1), release D_n (output off, the pull-up
   holds 1), then drop TXEN2: the return opens;
2. raise TXEN2: the return closes; then drive D_n again.

The eight D_n are GPIOs under 32: one write to one register releases them
together.

### One clock for eight outputs

Decided on 2026-12-16, in place of one clock line per output.

- The clocked outputs **all run at the same frequency**: the slowest strip, or
  the longest cable, sets it for the others. It was a setting of each output.
- They can have different lengths and mix APA102, SK9822 and LPD8806. The
  clock runs until the longest one is done; the others get zeros after their
  frame, which these strips ignore. Tried on 2026-12-16 with the encoder of
  the firmware (`encode_frame`, three clocked strips of 300, 37 and 60 pixels
  and one WS2812B on the same clock bit): every bit is right. With two
  different frequencies on that bit the frames are corrupt: the firmware must
  refuse it.
- The bus of the firmware stays 16 bits wide (PARLIO has no width between 8
  and 16): eight DATA, the clock, and six bits left. TXEN2 can be one of them
  and then be timed to the sample.

## DMX512 input

`dmx_in.kicad_sch`: the same isolated front end, receive only (driver disabled
by wiring), 120 Ω termination behind a solder jumper, JST-XH 3 numbered as the
XLR of the standard (1 = isolated common, 2 = Data−, 3 = Data+). Data arrives
on GPIO20. This port keeps an SM712: it is not made to survive 48 V.

## GPIO budget — can everything work together?

The header brings out 28 GPIOs. Seven are not free: 7 and 8 (I2C, shared with
the codec of the devkit), 37 and 38 (UART0, flashing and console), 45 (switches
the microSD supply), 54 (reset of the Wi-Fi coprocessor of the module, with
1 µF to ground: no fast signal can use it) and 36 (boot strap, must be high at
reset: it drives the backlight).

That leaves 21 GPIOs for 16 needs, so **yes: display, I2C, eight outputs in any
mode and the DMX512 input fit together, with an unmodified devkit, speaker
included**. The five that are left are the ones the devkit already loads: 24,
25, 32, 33 and 53.

| Function | GPIO | J1 pin | Note |
|---|---|---|---|
| Output 1: D | 2 | 21 | as V1 |
| Output 2 | 4 | 18 | as V1 |
| Output 3 | 22 | 12 | as V1 |
| Output 4 | 23 | 7 | |
| Output 5 | 26 | 31 | as V1 |
| Output 6 | 27 | 38 | |
| Output 7 | 5 | 16 | |
| Output 8 | 3 | 19 | |
| CLOCK of the eight outputs | 46 | 36 | through R64 (33 Ω), 10 kΩ to ground |
| TXEN2 (transmit / listen, common to the RS-485 outputs) | 1 | 22 | 10 kΩ to ground: silent from reset. Was the status LED |
| DMX512 input | 20 | 13 | was the chip select of the display |
| Display clock, data, DC | 0 · 6 · 21 | 23 · 15 · 11 | as V1 |
| Display reset, chip select | 47 · 48 | 37 · 33 | 10 kΩ to ground each: the display is held in reset until the firmware drives it |
| Backlight | 36 | 24 | as V1.1: straight to the BL input of the display, R3 pulls GPIO36 up |
| Status LED, 8 spare lines (J15) | U2 P02, P10–P17 | — | on the expander |
| Hardware version | U2 P04–P07 | — | strapped on the board through RN9 (4 × 10 kΩ): P04, P05, P06 to ground, P07 to 3.3 V, read as 1000. The firmware leaves these four pins as inputs; driving one by mistake does no harm |
| Not connected | 24 · 25 · 32 · 33 · 53 · 54 | 27 · 28 · 26 · 29 · 35 · 32 | used by the devkit, see below. The firmware holds 54 low |

GPIO46, 47 and 48 are fed by the LDO VO4 of the ESP32-P4, about 1.2 V until the
firmware sets it to 3.3 V ([`HARDWARE.md`](../../../../docs/HARDWARE.md#pinout)). They are used as outputs
only and pulled to ground: nothing puts 3.3 V on them before that.

What this buys compared with V1:

- **The speaker works on a stock devkit**: GPIO53 is no longer an LED line, so
  R52 stays in place and the firmware drives the amplifier enable on it. A
  devkit that has the R52 mod works too.
- **Flashing without the hand-soldered resistor**: the pull-up that holds
  GPIO36 high at reset is on the board (R3), as R33 on the V1.1 shield. The
  backlight is wired as on V1.1, PWM active high: nothing changes in the
  firmware.
- **Clocked strips on output 8**: on V1 its CLOCK is on GPIO54 and carries the
  1 µF of the devkit (see below).
- **The I2C bus on a socket**, J14 (JST-SH 4, vertical, for the encoder):
  1 GND · 2 3V3 · 3 SDA · 4 SCL. The bus serves the codec, the encoder and the
  two expanders.

This differs from the pin plan of the product page (outputs on GPIO 2, 3, 4, 5,
22, 23, 24, 25, DE on 33, return through a multiplexer on 26 and 46–48,
backlight on 32). **To be validated before the firmware board file is
written.**

### What the devkit already puts on these pins

Read on 2026-12-14 on the Waveshare schematics of the devkit and of its module
(ESP32-P4-Module V1.1) and on the ESP32-P4 datasheet. Nothing here was
measured on a board.

| GPIO | On the devkit | For the shield |
|---|---|---|
| 54 | `C6_CHIP_PU`, reset of the ESP32-C6: 10 kΩ to 3.3 V and 1 µF to ground | not connected. The firmware holds it low: the C6 stays in reset |
| 53 | enable of the speaker amplifier through R52 (0 Ω), 10 kΩ to ground | not connected: left to the amplifier |
| 32, 33 | 2.2 kΩ to 3.3 V each (I3C connector) | not connected |
| 24, 25 | the "USB1.1" Type-C port; USB pull-up on 25 after reset | not connected: that port can be used |
| 6 | GPIO2 of the ESP32-C6 | data of the display: free as long as the C6 is in reset |
| 7, 8 | 2.2 kΩ to 3.3 V each | the bus already has its pull-ups, see the checks below |
| 0, 1 | 32.768 kHz crystal between them, 22 pF to ground each | clock of the display and TXEN2: fine, if the firmware does not select that crystal |
| 36 | 10 kΩ to 3.3 V on the module V1.1 | R3 also covers a module that has no pull-up |
| 3.3 V pin | buck regulator marked 3 A max | room for the shield on paper |

Nothing else is on GPIO 2 to 5, 20 to 23, 26, 27, 46, 47 and 48.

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
- **Top band**: on the edge, left to right, the header of the spare lines (J15,
  AUX), the encoder socket (J14, vertical, the I2C pull-ups on its back) and
  the display connector (J13), their outer sides on one line. Under them the
  two expanders: U2 with the four version straps (RN9) on its back, then U1
  with the pull-down arrays of its sixteen mode lines, which leave for the
  corridor. Then the status LED.
- **DMX512 input**: one more row above CH8, at the pitch of the others, its
  island below its barrier line. Its connector is further left than those of
  the outputs, clear of the screw H1; the termination jumper is between the
  two.
- **Bottom band**: 5 V input (J10) and its capacitors; next to the foot of the
  corridor, the pull-up arrays of the DATA lines, the series resistor and the
  pull-down of the clock, and the pull-down of TXEN2.
- **Two sides**: 97 parts on the component side, 135 on the solder side. The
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
  pin 2 of its two DC/DC; and round the screw H2, along the top band, to the
  DC/DC of the DMX512 input. 3.3 V: from pin 1 round H2 to a line along the top
  band; from pin 17 across the corridor to a lane against the 5 V one, and from
  it a line along the middle of each band of logic. Nothing of the supplies
  goes through the mouth of the corridor, next to H2: it is the narrowest place
  of the board. The two lanes of the corridor are on In2, against its west side
  and against each other: no via can be put above them, so they are kept
  narrow.
- **Each DC/DC** has its two capacitors and its minimum load tied to its pins
  by short tracks of 0.5 mm.
- **Everything else is routed by `gen/gridroute4.py`**, a maze router on a
  0.15 mm grid: the signals, the short tracks from each pad to the supply
  lines, and a via from each ground or isolated-supply pad to its plane.
  4700 tracks and 493 vias. The nets negotiate their place: each is routed
  again and again by the cheapest way, where passing too close to another
  net is allowed but has a price that goes up round after round, until no two
  routes are within clearance (31 rounds here). Two nets that go on clashing
  pay more and more for each other's ground, so that one of them ends up
  going somewhere else instead of crossing the other a little further along.
  The router keeps the clearance of the board, the larger one that a
  footprint asks around its own pads (0.2 mm for the optocouplers), and the
  hole clearance between two vias of one net. Where a way ends in the copper
  of a wider line, or where two ways of a net meet half a grid step apart,
  its last segment joins nothing more and KiCad reports one as a dangling
  end: `drop_stubs` takes them out (687).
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
- **Placement of 2026-12-17** (encoder socket on the edge, DMX512 input one
  row down), checked on 2026-12-20 with the coordinates of the board against
  the bodies of the devkit. The devkit only covers board x 132.5 to 188.5:
  the DMX512 input is beside it, not above it. Under that block there is only
  the edge of the devkit and a USB-C connector that overhangs it by 1.1 mm,
  top 3.25 mm above the devkit board; the pins of the DMX512 connector end
  6 mm higher. Nothing of the devkit is under the header J15 and the encoder
  socket: they are beyond its top edge.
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
The three-pin sockets (B3B-XH-A, C144394) needed nothing. This was before the
common clock: make the production files again and run the check again, with the
74LVC2G04 (C10428), R64 and R65, which were not in it.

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
- In TTL the open relay couples the edges of DATA inverted into pin 3 through
  its 20 pF. Estimate with the clock on: 0.3 V for a few nanoseconds, while
  CLOCK is low, half a period before the edge where the strip reads DATA;
  check with a clocked strip. Without clock, pin 3 is released and follows
  some of it: nothing reads that wire on a WS281x strip, and the satellite
  has 10 kΩ to ground on it.
- Clock: one GPIO drives eight isolators through R64 and a tree of tracks with
  no termination, 115 mm long to the farthest one (output 8). Look at the
  edges there at 8 MHz; a bounce would be a clock pulse too many. R64 (33 Ω)
  and the drive strength of the pad are the two settings.
- The optocoupler LED is fed by the expander: P1n gives about 5 mA and P0n
  takes it. Check the level of TXEN1_n under that load (2 V at least at the
  74LVC1G332).
- A mode change is not instant: the relay takes up to 2 ms and the optocoupler
  has its own delay, so both transceivers can drive pin 3 for a moment. They
  limit their current; set the mode once, before the first frame.
- Short of an output in TTL: the transceiver may take 250 mA, more than the
  200 mA of the DC/DC. Check that the isolated rail drops and comes back
  without harm.
- The B0505S is not regulated: a 330 Ω across its output keeps its minimum load. Measure the
  isolated rail with the output idle; it must stay under 5.5 V.
- Backlight: the display module is taken to have its own switch behind BL
  (seen on the bench: with its supply unplugged, driving BL lights nothing),
  so GPIO36 drives BL directly and the LED current comes from pin 2 of J13.
- 3.3 V of the devkit: at most one LED per output is lit, the relay's in
  RS-485 or the optocoupler's in TTL with clock, about 6 mA each, so 50 mA for
  eight outputs, plus the display and its backlight (75 mA typical for the panel).
  The Waveshare schematic marks the regulator of that rail 3 A max: measure
  the rail with everything on.
- GPIO54: with the devkit unpowered, measure the capacitance between pin 32
  of its header and ground. About 1 µF is expected from the schematic of the
  module V1.1; an earlier module may differ.
- I2C pull-ups twice: the devkit has 2.2 kΩ on SDA and SCL, the shield adds
  R1 and R2 (2.2 kΩ) and the encoder its own 10 kΩ. That makes 0.99 kΩ, for a
  minimum of 0.97 kΩ at 3 mA: within the rule, with no margin. Leave R1 and R2
  out, or fit 10 kΩ.
- The SM712 of the DMX512 input follows the product page. A 48 V supply held
  on that pair would destroy it (and the 120 Ω termination if its jumper is
  closed): leave it out if that fault must be survived there too.
- In RS-485 the disabled bottom transceiver stays on the D+ wire: one more
  receiver load and a few picofarads on that wire only. Check the edges at
  8 Mbit/s.
- The 74LVC1G332 is a Tech Public copy at JLCPCB (code in the fields).
- Firmware: written for this board, tried on a simulated one only. To check on the
  first board:
  - the version is read at 0x21 before any pin is driven
    ([`HARDWARE.md`](../../../../docs/HARDWARE.md#which-shield));
  - LDO VO4 at 3.3 V before the clock and the display are used; GPIO54 low for
    good; GPIO53 high, the amplifier enable and nothing else;
  - D_n inverted in the GPIO matrix in TTL, not in RS-485, again after each
    creation of the bus driver;
  - one bit clock for all the clocked outputs, on one bus bit;
  - the turn-round of D_n described above, during the search for the cards.
  The aux expander is only read: its status LED and its other outputs are not
  driven yet, and the DMX512 input and output are not in the firmware.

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

The routing takes about 5 minutes and gives the same board at every run.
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
schematic; 4107 tracks and 503 vias in all. The four modes of the eight
outputs, worked out from the netlist (who drives pins 2 and 3, what comes back
on D_n), are those of the table above (2026-12-16, with the change to one
common clock). Board checked on 2026-12-17, after the encoder socket was put in
line with the display connector; two runs from scratch gave the same copper.
