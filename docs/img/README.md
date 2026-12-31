# Images

Every figure of the docs and of the site. The site serves this folder as `/img/`.

**Drawn by hand** (SVG, white background):

| | Shows | Used by |
|---|---|---|
| `architecture-overview.svg` | from the network to the light | ARCHITECTURE |
| `frame-pipeline.svg` | a frame through the two cores and the DMA | ARCHITECTURE |
| `task-topology.svg` | tasks, cores, priorities | ARCHITECTURE |
| `clock-tree.svg` | the clock of the bus | PROTOCOLS |
| `nrz-encoding.png`, `clocked-encoding.png` | a bit on the wire | PROTOCOLS |
| `level-shifter.svg` | 3.3 V to 5 V | HARDWARE |
| `peripherals-wiring.svg` | the knob and an OLED on I2C | HARDWARE |
| `logo.svg` | the frog | site |
| `frog-anim.svg` | the frog, animated: also the source of the boot splash (`firmware/tools/splashgen`) | site |
| `og-cover.svg` → `og-cover.png` | the cover of a shared link, exported with `rsvg-convert` | site |

**Generated**, never retouched. Run the tool again after a change of interface or of effect:

| | By | Used by |
|---|---|---|
| `web-*.png` | `firmware/tools/screenshots/shots.py`: the real page, on a simulated box | PATCH, SHOW_CONTROL, site |
| `ui-nv3007-home.png` | the same, from the emulator | site |
| `effects/*.png` | `firmware/tools/effects_gallery/gallery.py`: the renderer of the firmware | SHOW_CONTROL |

**Photos and renders** (JPG, 1600 px wide at most):

| | Shows | Used by |
|---|---|---|
| `rack-full.jpg`, `rack-open.jpg` | the rack, closed and open, from the same camera | README, HARDWARE, site |
| `rack-closeup.jpg` | the screen and the knob. The site darkens its left side for the title | site |
| `satellite-box.jpg` | the satellite in its case | README, HARDWARE, site |
| `pixfrog-shield.png`, `pixfrog-sat.png` | the boards, from KiCad | HARDWARE, `hardware/` |
| `board-hero.jpg`, `hardware-pinout.jpg` | the dev-kit and its header | HARDWARE |
