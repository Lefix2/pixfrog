# RibBit

The protocol between a pixfrog output and the cards on its cable: LED bars, strip controllers
and supplies. One pair, both ways in turn. Images go down the line, one card answers after each.

> **Version 1, not tried yet.** The boards are drawn and nothing has been on a cable. pixfrog sends
> the images and finds the cards, on simulated lines only; the cards have no firmware. What the
> first boards have to confirm is [at the end](#to-measure).

```text
 pixfrog ═══ supply card ═══ bar ═══ bar ═══ … up to 254 cards
 output n    position 1      2       3
             each ═══ is its own cable, with one driver at a time
```

## On a pixfrog

**RibBit needs the V2 shield.** The box reads which shield it is on when it starts
([HARDWARE](HARDWARE.md#which-shield)). On any other one, RibBit and the search for the cards are not
offered anywhere: page, display, console or API.

With it, `RibBit` is one more protocol for an output, whatever the bars. Its settings are under it,
on the page and on the box (*Rig*, the output):

| Setting | | Kept by |
|---|---|---|
| **Autodetect** | finds the cards of this line and sets the output up | |
| Rate | 8 Mbit/s, or 4 for long cables | the output |
| Bars | the settings of [any fixture](PATCH.md#fixtures), bar by bar or several at once: direction, brightness, white balance, grouping | the output |
| White LED | with them: *Substitute*, *Add* or *Off*, as on an [RGBW strip](PROTOCOLS.md) | the bar, written in it on save |

**Autodetect** is for one line, the one of that output. Its supplies come on one after the other and
every card says who it is, in about a second, three more when the line ends with a supply. The bars
stay dark, and the other outputs hold their image meanwhile.

**The fixtures of the output are its bars**, F1 the first on the cable: nothing is added, sized or
moved by hand, and there are no dead LEDs. A bar takes the settings of its place on the line: one
that replaces another of the same length needs none. Only its white LED does what it was last told,
which the list shows. The *Line calculator*, under *Tools*, is filled in from them.

- Nobody answers: nothing changes. A card that cannot be read ends the search: the cards before
  it are kept, and the cable to look at is the one before that card.
- It is done once. After a change on the line, run it again.
- **An output sends 1024 LEDs**: 8 bars of 120, or 17 of 60. The first bar past that, and those
  behind it, stay dark. So does a bar that does not know its LEDs.
- RGB and RGBNW bars can share a line: every bar gets red, green and blue, and works its white out.
  So a desk does not drive the W of each pixel, and the White channel of a fixture goes on the three
  colours.
- The cards found stay in the box and are not in its backup.

**Without the boards**, a [bench build](https://github.com/Lefix2/pixfrog/tree/main/firmware#build)
pretends that the shield and the cards are there.

Not done yet: reading the cards during the show, [measuring the line](#before-the-show) and keeping
its ceiling, [service](#service).

## The line

| | |
|---|---|
| Pair | RS-485 in the order of DMX512: 2 = D−, 3 = D+. 120 Ω at both ends of every cable |
| Bytes | 8N1, least significant bit first, idle at 1 |
| Rate | **8 Mbit/s**, or **4 Mbit/s** on an output whose cables are long. A card tries both until a header is right |
| Start of a frame | BREAK: 24 bits at 0, then 4 bits at 1. A card takes 20 bits at 0 or more for a BREAK |
| Numbers | 16 bits, low byte first |

Every card reads each byte and sends it on with its own clock, at most **2 bytes later**. Noise
on a cable stops at the next card: only the length of each cable counts, not that of the line.

## The image

One frame per image and per output: a header, then **one slice per card, in the order of the
line**.

| Byte | Header | |
|---:|---|---|
| 0 | TYPE | `0x01`. A card passes on a type it does not know, and does nothing else |
| 1 | POS | the controller sends 0, each card adds 1 before passing it on. A card that receives *k* is at position *k* + 1 |
| 2 | REP | position of the card that answers, 0 for none |
| 3 | ASK | the page it answers with: 0 status, 1 identity, 2 update |
| 4–5 | LONG | bytes of slices that follow |
| 6 | CRC-8 | of bytes 0 to 5 |

| Bytes | Slice | |
|---:|---|---|
| 1 | KIND | what the data is |
| 2 | LEN | bytes of data |
| LEN | data | |
| 2 | CRC-16 | of KIND, LEN and the data |

| KIND | Data |
|---|---|
| `0x00` | none: the card keeps what it shows |
| `0x01` | pixels: red, green, blue, 8 bits each, whatever the strip |
| `0x02` | pixels, 16 bits per colour: reserved |
| `0x10` | output, 1 byte: bit 0 on, the 48 V of a supply or the 12 V of a bar. For a supply, bit 1 half power (4 A), bit 2 rearm, when it goes from 0 to 1 |
| `0x20` | settings, see [service](#service) |
| `0x21` | locate, no data: the card blinks while it gets this in place of its pixels |
| `0x22`, `0x23` | firmware: a block, the end |

- Gamma, white balance, brightness and the ceiling of the line are done by the controller. The card
  knows its strip: it puts the colours in its order, and makes the white from them as its
  [setting](#service) says.
- A card ignores a KIND that is not for it. A bar put in the place of a supply does no harm.
- A bar switches its 12 V on with the first pixels it gets, unless `0x10` said otherwise since.
- **All the cards show at the end of the frame**, 2.5 µs apart from one to the next at 8 Mbit/s.
- A card whose slice is wrong keeps the image it had.
- A card that is still writing its strip then shows the last complete image it received.

**CRC-8**: polynomial `0x07`, initial value `0x00` (`123456789` gives `0xF4`). **CRC-16**:
polynomial `0x1021`, initial value `0xFFFF`, nothing reflected (`123456789` gives `0x29B1`).

When a header is wrong, the card does nothing with the frame and passes it on with a wrong CRC-8,
so that the next ones do the same.

## The answer

After the frame, the cables between the controller and card REP turn round.

| Time at 8 Mbit/s | |
|---|---|
| 0 | last bit of the frame. The sender of each cable goes silent, the fail-safe of the receivers reads 1 |
| 10 µs | cards 1 to REP drive the cable towards the controller, at 1 |
| 20 µs | card REP sends a BREAK and 18 bytes, the cards before it pass them on |
| 51 µs + 5 µs × cards | end of the slot: everyone is back in the normal direction |
| 20 µs later | the next BREAK may start |

- Each card counts from the end of the frame **it** received.
- A card that hears no answer turns back by itself 5 µs after the time the answer should have
  ended.
- **No card drives the cable towards the controller for longer than the slot**, even if its
  firmware hangs. This is done by the PIO, not by the program.

The answer is always 18 bytes: the page asked, 15 bytes, and the CRC-16 of the 16. Page 2 is in
[service](#service).

| Bytes | Page 0, status | Page 1, identity |
|---:|---|---|
| 0 | `0` | `1` |
| 1 | flags, below | model: 1 bar or strip, 4 supply |
| 2 | wrong headers and slices, low byte of the count | version of RibBit |
| 3 | the same, high byte | firmware, major |
| 4 | temperature, °C, signed | firmware, minor |
| 5–6 | 48 V at the input, 10 mV | pixels |
| 7–8 | output, 10 mV: strip, or 48 V of the supply | 7: kinds accepted in bits 0 to 5, below, setting of the white in bits 6 and 7 · 8: LEDs per pixel in bits 0 to 3, 4 when one is white, strip in bits 4 to 7 |
| 9–10 | current on the 48 V, mA: drawn by the strip of a bar, given by a supply | the most: a bar may draw, 0.1 W; a supply may give, mA |
| 11–12 | highest current since the last status, mA | 11–15: serial number |
| 13 | trips of the breaker | |
| 14–15 | 0 | |

Flags: 0 just started, identity not read yet · 1 fault · 2 too hot · 3 input too low · 4 asks for
less · 5 output on · 6 standby.

Kinds accepted: 0 pixels of 8 bits · 1 pixels of 16 bits · 2 output · 3 settings · 4 locate ·
5 firmware.

**To find a bad cable**: a wrong slice stays wrong all the way down. The bad cable is the one just
before the first card whose count goes up.

## The controller

- It sends images without a pause, even when nothing moves. Every image says that the supplies are
  on.
- **All the RibBit outputs talk together and listen together** (`TXEN2` is common to the eight).
  Their frames end on the same sample: a short one starts later. The eight answers come back
  at the same time, one per output.
- It reads them with PARLIO RX, 8 lines at 32 MHz. The UARTs of the ESP32-P4 stop at 5 Mbit/s.
- **Finding the cards**: a frame without slices, REP = 1, 2, 3… and ASK = 1, until nobody answers.
  A card has 100 ms to answer, the first one 500 ms. When a supply answers, it is told to switch on
  and the next card has 3 s: it starts. This is done at **4 Mbit/s** through a UART, whatever the
  rate of the output.
- During the show, from time to time, REP is the position after the last one.
- Flag 0 in a status: the card has restarted or has been replaced, so its identity is asked again.
- Three questions without an answer: the card is reported missing. So is everything after it. The
  bars after a supply that is off are not missing: they have no power.
- DMX512 outputs stay out of this: they always transmit.
- WS281x outputs share the bus with RibBit, so **the slowest output sets the rate of the
  images**, as today.

## Before the show

What a line may take is worked out **before** the show, by the controller, and does not change during
it. The controller knows the line: it asks it.

1. **Who is there.** It asks every card for its identity: supplies and bars, in order, with their
   pixels, what they do with their white LED and the most they may draw.
2. **In the dark.** The supply is on and the 12 V of every bar off (`0x10`, bit 0 at 0). Almost no
   current flows, so every card should read the voltage of the supply: what differs is the error of
   that card, kept for the next step.
3. **With light.** The 12 V come on, then the whole line goes up in grey, 5 % at a time, one second
   each. At every step the controller reads the voltage and the current of each card. It stops
   before a limit, at 60 % of it. Nobody has to look: a button starts it, it takes about 20 s.
4. **The sums.** From bar to bar, the volts lost divided by the amps that go through give the
   resistance of each cable, hence its length. What a bar takes goes straight up with the light,
   so the steps give what it would take at full.
5. **The ceiling.** The highest level at which the line, with everything lit, stays within the four
   limits below. It is kept with the line, and shown with what sets it.

| Limit of a line | |
|---|---|
| Current of the supply | 8 A, 4 A at half power |
| Voltage at the last bar | 36 V |
| Lost in the cable | 10 % |
| Into a bar | what its identity says, 48 W |

- The resistance of 1 m of 2 mm², there and back, is 0.02 Ω: 80 mV at 4 A, four steps of the ADC of a
  card. One cable is known to about a quarter, the whole line much better.
- A cable that loses much more than its neighbours is a bad contact: the controller names it.
- A line that has changed since, one card more, one less or another serial number, has to be
  measured again: the controller says so.

**Without the line at hand**, the *Line calculator* of the page does the same sums from the length
of the cables, their copper and the bars: how much current, the volts at the last bar, the ceiling,
and the copper that would do. It allows 10 % of drop, a little less than the two limits of the cable.

## Power

| | |
|---|---|
| The controller | sends no image above the ceiling of the line. It reads the status of the cards, and does no sums on the images |
| A bar | shows what it is sent, as it is sent. **It never dims by itself.** It may ask, with flag 4 |
| The supply card | **the only one that cuts the line**: its breaker trips in hardware between 8.1 and 10.3 A, without waiting for the firmware |

**A bar that asks.** It raises flag 4 when it has been over what it may draw for 100 ms, when it is
too hot or when its input is too low; flags 2 and 3 say why. The controller then lowers the
**whole line**, evenly, by 5 % a second until no bar asks, and says so on its page. It does not go
up again by itself: a bar that asks means that the line is not the one that was measured.

**A bar has no electronic fuse**, and its 48 V goes straight through to the next one. A short on its
converter blows its 2 A fuse, a short on the 48 V of the line is for the breaker of the supply.

## Without a signal

| | |
|---|---|
| A bar | holds its image 2 s, then fades to black in 1 s |
| A supply | keeps its output on, then cuts the 48 V after 10 min |
| A supply that starts | output off until it is told |

## Service

In a bar, the USB-C connector of the card is under the LED cards. So what it takes to run a bar
comes by the line, in the slice of the card, in place of its pixels.

**Settings**, `0x20`: a list of 3 bytes each, the key and a value of 16 bits. The card keeps them in
flash, and shows them in its identity.

| Key | Value | From the factory |
|---:|---|---|
| 1 | pixels | 0: the bar stays dark until it is set |
| 2 | strip: 1 WS2815, 2 WS2812B, 3 WS2811, 4 SK6812, 5 WS2814, 6 APA102, 7 SK9822, 8 LPD8806 | 1 |
| 3 | LEDs per pixel: 3 RGB, 4 RGBNW | 3 |
| 4 | most it may draw from the 48 V, 0.1 W | 480, about 3.8 A at 12 V, for a connector of 4 A |
| 5 | white LED: 0 substitute, the part that red, green and blue share goes on it, 1 off, 2 add, on it as well | 0 |

The controller writes a setting, then asks the card for its identity until it shows: that is how it
knows that the card took it.

**Firmware**, out of a show: the blocks go to all the cards of a model at once.

| Bytes | Block, `0x22` | End, `0x23` |
|---:|---|---|
| 0 | model | model |
| 1–2 | version: major, minor | the same |
| 3–4 | number of blocks, 512 at most | the same |
| 5–6 | number of this block, from 0 | 5–8: CRC-32 of all the blocks |
| 7–262 | 256 bytes | |

1. The controller sends every block once, then asks each card for page 2 and sends again what is
   missing.
2. On the end, a card that has every block and the right CRC-32 writes the new firmware next to the
   old one, then starts it.
3. A new firmware that does not see a right header within 10 s gives way to the old one.

| Bytes | Page 2, update |
|---:|---|
| 0 | `2` |
| 1 | 0 nothing · 1 receiving · 2 complete · 3 wrong CRC-32 · 4 not written |
| 2–3 | blocks received |
| 4–5 | first block missing |
| 6–15 | 0 |

- 100 KB take about 4 s, whatever the number of bars.
- A card passes the frames on during all of this, even while it writes its flash: that code runs
  from RAM. 512 blocks are 128 KB, so a card can hold the whole firmware until it is checked.
- The loader that picks between the two firmwares is in the first one, written over USB **before the
  bar is closed**.

## What fits

With the answer of the last card. A byte is 10 bits, the header 7 bytes, and a slice adds 5.

| Line | Rate | Frame | Slot and pause | Images per second |
|---|---|---:|---:|---:|
| 1 supply, 8 bars of 120 pixels | 8 Mbit/s | 3.67 ms | 0.12 ms | **264** |
| the same | 4 Mbit/s | 7.34 ms | 0.18 ms | 133 |
| 1 supply, 17 bars of 60 pixels | 8 Mbit/s | 3.95 ms | 0.16 ms | 243 |
| the same | 4 Mbit/s | 7.90 ms | 0.27 ms | 122 |

These are the longest lines: an output sends 1024 LEDs. A bar writes 120 RGBNW pixels to its strip in
5.1 ms, 196 times a second at most; the box goes up to 120 images per second. With strips on the
other outputs, working the images out takes longer than sending them: four lines and four strips of
512, 5300 LEDs in all, were measured at 58 images per second.

The power comes next. On 5 m of 2 mm², then 1 m from bar to bar:

| Ceiling, bars of 120 pixels | One bar at full | 1 bar | 8 bars |
|---|---:|---:|---:|
| RGB, or RGBNW on *Substitute* or *Off* | 43 W | 100 % | 100 % |
| RGBNW on *Add*, the four at full | 78 W | 55 %, its connector | 53 % |

43 W and 78 W come from the datasheet: 15 mA per LED, 12 more when the white is on with the
colours. To be [measured](#to-measure).

With eight lines of 9 cards, every status is read again in 9 images: 75 ms at 120 images per
second.

## Example

A supply that is told to switch on, a bar of two pixels, red and green, and the bar that answers.

```text
controller   01 00 02 00 11 00 47   10 01 00 01 76 b8   01 06 00 ff 00 00 00 ff 00 da 24
after card 1 01 01 02 00 11 00 25   the same slices
answer       00 21 00 00 1f 68 12 b3 04 89 03 c2 03 00 00 00 c7 b0
```

The answer reads: just started, output on, no error, 31 °C, 47.12 V, 12.03 V, 905 mA, highest
962 mA.

## To measure

On the first boards:

- the delay of a card, 2 bytes wanted;
- the time a card takes to find the rate, when the output goes from the 4 Mbit/s of the search to 8;
- the time a bar takes to answer once its supply is on, 3 s allowed;
- the turn-round, without a false byte;
- the time the controller takes to let go of its DATA pins, 20 µs at most;
- the error count over several hours, on the cable of the bars and on the one to the supply;
- the link between the controller and the supply card, which has no common wire unless R1 is fitted;
- a bar at full on the 48 V side, colours, white, then both, to set the limit of 48 W;
- the volts a card reads against a meter, in the dark and under load: the sums before the show rest
  on them.
