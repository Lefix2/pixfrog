// Emulator-facing telemetry injection for the dmx_manager host stub.
// Lets the agent API drive the HOME dashboard (FPS, packet count, per-channel
// activity dots) without a real DMX engine.

#pragma once

#include <cstdint>

void emu_dmx_set_stats(uint32_t fps, uint64_t pkts);
void emu_dmx_set_cpu(int core0, int core1);
void emu_dmx_set_pkts(uint64_t pkts);
void emu_dmx_set_active(int ch, bool on);
void emu_dmx_set_failsafe(int ch, bool on);
// Prints what the SHOW menu drives (`dump show`).
void emu_dmx_dump_show();
// Fake microSD: `n` files show1.fseq..showN.fseq (0 = no card).
void emu_fseq_set_files(int n);
