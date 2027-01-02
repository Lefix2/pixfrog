# Network inputs

What the box listens to, and what it answers.

| Input | Port | On by default | Setting |
|---|---|:---:|---|
| [Art-Net 4](#art-net) | UDP 6454 | ✓ | |
| [sACN (E1.31)](#sacn) | UDP 5568, multicast | | `sacn_enabled` |
| [OSC](#osc) | UDP 8000 | | `osc_enabled`, `osc_port` |
| [FPP MultiSync](#fpp-multisync) | UDP 32320, multicast | | `fpp_remote` |
| [Commands of another pixfrog](#commands-of-another-pixfrog) | UDP 6454 | | `follow_live` |
| [Web UI and API](API.md) | TCP 80 | | `web_enabled` |

An input that is off opens no socket. They are switched in *Network* on the web page,
in *Box → Network* on the box, or with `global <setting> 1` on the console.

**Address.** DHCP or static, applied at once. Without a DHCP server the box takes
169.254.x.x, or 2.x.x.x (Art-Net) if set so.

**Security.** A show network is trusted here. Art-Net, sACN and OSC have no password:
whoever is on the network can play the box. The [web password](API.md#password) protects
what is stored.

## Universes

Every input that carries DMX fills the same pool of 72 universes, so an output does not
care where its data comes from. Art-Net and sACN use the same number: universe 5 is
Art-Net port-address 0.0.5 and sACN universe 5.

- **Two sources on one universe** are merged, highest value or latest value first
  (`merge_mode`), across Art-Net and sACN.
- **A universe that stops** keeps its last values until the signal-loss delay of the
  output ends. Then the output holds, goes dark, shows a colour or plays a scene, as set.
- **Sync.** Until a controller sends one, universes show as they arrive. From the first
  sync on, they wait for the next, so an output over several universes never shows half
  of two frames. Without a sync for 4 s (Art-Net) or 2.5 s (sACN), the box runs free
  again.

## Art-Net

| Opcode | What the box does |
|---|---|
| `ArtDmx` | fills a universe, on its full 15-bit port-address |
| `ArtSync` | shows the universes received since the last one |
| `ArtPoll` | answers one `ArtPollReply` per universe it listens to, in the order of the patch: pixels and fixtures of each output, then the control universe |
| `ArtAddress` | changes the names, the merge mode, or the universe of a reply; the patch follows |
| `ArtIpProg` | changes the IP address, at once |
| `ArtTrigger` | key 3 (KeyShow): plays scene *n*, 0 stops them all. Key 1 (KeyMacro): blackout, 1 toggle, 2 on, 3 off |
| `ArtTimeCode` | keeps a sequence that is playing on the time of the desk; it never starts one |
| `ArtCommand` | [commands of another pixfrog](#commands-of-another-pixfrog) |

Each output holds its full port-address, so one box can span several subnets. The node
report says which outputs show a scene that hides what the desk sends.

## sACN

Multicast groups are joined for the universes of the patch and follow it within 5 s.
Unicast works too.

- The source with the highest priority wins; equal ones are merged.
- A source is forgotten after 2.5 s of silence. One that ends its stream is dropped at
  once, and the signal-loss setting takes over.
- Late and duplicate packets are dropped, preview data is ignored.

## FPP MultiSync

The box follows an FPP or xSchedule master: it plays the `.fseq` of the same name on its
own card, stops with the master, joins a show that has already started, and corrects
itself beyond 100 ms.

## OSC

OSC 1.0, messages and bundles. A bundle is done at once, whatever its time tag. The box
answers nothing.

Off by default: *Network → OSC* on the page, *Box → Network → OSC* on the box, or `global osc_enabled 1`.
The document of the [configuration](PATCH.md#the-document) lists the addresses of a show.

| Address | Acts on |
|---|---|
| `/pixfrog/<command>` | the whole box |
| `/pixfrog/group/<number or name>/<command>` | a group |
| `/pixfrog/all/<command>` | everything, but what the groups have of their own |
| `/pixfrog/layer/<1..4>/<command>`, `/pixfrog/layer/<1..4>/group/…` | the same on a [layer](SHOW_CONTROL.md#layers), the first otherwise |

The number or the name of a group can be a pattern (`*`, `?`, `[1-4]`, `{Top,Bar}`), case does
not matter, and `_` stands for a space.

| Command | Value |
|---|---|
| `scene` | a scene, by number or name; 0 stops |
| `scene/<number or name>`, `scene/stop` | the same, as buttons |
| `color/<1..4>` | a colour of the look: type `r`, three numbers, or `"#rrggbb"`; `"off"` gives back the scene's. `color/*` for all four |
| `color/<1..4>/r`, `/g`, `/b` | one component |
| `colors` | one to four colours at once; `"off"` |
| `effect`, `palette` | by number or name; 0 = the scene's own |
| `speed` | 128 = as stored, 1 = ÷ 10, 255 = × 10 |
| `param` `generator` `wave` `rate` `spread` `width` `attack` `decay` `block` `groups` `wings` `reverse` `mode` `across` `turn` `x` `y` `phaser_only` | the fields of [`set`](SHOW_CONTROL.md#the-command), by value or by name; `"off"` or nil = the scene's own. An `across` along the fixtures is asked for by its number, 0 |
| `master` | 0–100, or 0.0–1.0 |
| `blackout` | 1 or nothing = dark, 0 = lit, `"toggle"` |
| `strobe` | Hz, 0–25 |
| `release` | gives everything changed by hand back to the scenes |

For a layer: `/pixfrog/layer/<1..4>/level`, 0–100 or 0.0–1.0, and `/blend`, `cover` `add` `max`
`mask`.

For the whole box only:

| Command | Value |
|---|---|
| `trigger/<1..32 or name>` | a [trigger](SHOW_CONTROL.md#triggers): 1 = its button is down, 0 = up. Without a value, each message turns it on, then off |
| `bpm` | the tempo. `bpm/<low>/<high>` takes a share, 0–1, of that range |
| `beat`, `tap` | a beat falls now; a tapped tempo |
| `freeze` | 1 or nothing, 0, `"toggle"` |
| `fade` | seconds from one look to the next; `"off"` = as set |
| `fseq/play`, `fseq/loop` | a file name, `.fseq` optional; or `fseq/play/<name>` as a button |
| `fseq/playlist`, `fseq/stop` | buttons |

- **An integer is the value, a float is a share of it.** `speed 128` and `speed 0.5` say
  the same. BPM, Hz and seconds are what they say in both.
- **Lists count from 1**, as the pages do.
- **A button** acts without a value or with anything but 0, so its release does nothing.
- **What is not understood** is counted (`osc_refused` in `GET /api/status`) and logged.

Setting up a grandMA or Resolume:
[one rhythm, one set of colours](SHOW_CONTROL.md#one-rhythm-one-set-of-colours).

## Commands of another pixfrog

When the Live screen of a box plays [several](SHOW_CONTROL.md#several-boxes), that box
tells the others what to do with an `ArtCommand`, unicast:

| Field | Value |
|---|---|
| EstaMan | `0x7FF0`, one of the codes kept for prototypes |
| Data | `Show={…}&`, null-terminated, 512 bytes at most |

`{…}` is the body of [`POST /api/show`](SHOW_CONTROL.md#the-command), so any program that
sends UDP can do the same. The differences:

- **Names, not numbers.** An index means the lists of the box that receives. Name the
  scenes, effects and groups, and send a palette as its `colors`.
- **It does what it can.** What the box does not have, or does not know, is left out
  rather than refused.
- **Sent twice**, against losses: `"toggle"` is not taken.
- **`"clock": [show, flash]`**, in ms, sets the clocks of the effects and of the strobes.
  Every command carries them, at least one every ten seconds, which is what keeps the
  boxes in step.
- **`"within"`** is the outline of the shared stage, on the plan of the box that receives.
- **`&` ends the command.** Inside the JSON, write `\u0026`.
