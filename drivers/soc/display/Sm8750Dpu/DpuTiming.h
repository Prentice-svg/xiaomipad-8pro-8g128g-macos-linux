// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dynamic refresh-rate switching on a lit video-mode panel (60 / 90 / 120 / 144 Hz on Xiaomi Pad 8 Pro).
// Adapted from upstream Sm8750Dpu DpuTiming.h with Novatek NT36532 rate-group (0xB2/0xB3) DCS support when
// switching across rate groups (e.g. 120/60 Hz <-> 144/90 Hz). All four piano modes share the same DSI link clock.
#pragma once
#include "DpuColdLink.h"
#include "DpuPanel.h"
#include "DpuSlices.h"

namespace sm8750dpu {
namespace timing {

using namespace slices;

constexpr uint32_t kLatchUs = 84000;   // msm dpu_encoder_phys.h KICKOFF_TIMEOUT_MS
// INTF_CONFIG2 (sde_hw_intf_setup_timing_engine for DPU 12): peripherals latch with CTL flush at INTF_PROG_DR_START.
constexpr uint32_t kDynamicRefresh = (1u << 24) | (1u << 28);

// Next frame's fetch starts on the second line of the front porch.
constexpr unsigned fetchLine(const cold::LinkTiming &t) { return t.vtotal - t.vfp + 1; }

// sde_hw_intf_avr_setup extends the frame by whole lines before converting to pixel clocks.
constexpr uint32_t stillPeriod(const cold::LinkTiming &t, unsigned hz, unsigned stillHz)
{
  const unsigned target = (stillHz && hz > stillHz) ? stillHz : hz;
  return uint32_t(uint64_t(t.vtotal) * hz / target * t.htotal);
}

template <class Io>
void stage(Io &io, const cold::Image &to, unsigned hz, unsigned stillHz)
{
  // Qualcomm dsi_ctrl_async_timing_update(), master link first.
  for (unsigned l = 0; l < 2; ++l) {
    io.wr(dsiReg(l, kDsiTimingDb), 1);
    io.wr(dsiReg(l, kDsiActiveH), to.dsi.activeH);
    io.wr(dsiReg(l, kDsiActiveV), to.dsi.activeV);
    io.wr(dsiReg(l, kDsiTotal), to.dsi.total);
    io.wr(dsiReg(l, kDsiActiveHsync), to.dsi.activeHsync);
    io.wr(dsiReg(l, kDsiVsyncVpos), to.dsi.vsyncVpos);
    io.wr(dsiReg(l, kDsiTimingFlush), 1);
  }
  const unsigned fetch = fetchLine(to.timing);
  for (unsigned i = 1; i <= 2; ++i) {
    io.wr(intfReg(i, kIntfHsyncCtl), to.intf.hsyncCtl);
    io.wr(intfReg(i, kIntfVsyncPeriod), to.intf.vsyncPeriod);
    io.wr(intfReg(i, kIntfAvrVtotal), stillPeriod(to.timing, hz, stillHz));
    io.wr(intfReg(i, kIntfVsyncWidth), to.intf.vsyncWidth);
    io.wr(intfReg(i, kIntfDispVStart), to.intf.dispVStart);
    io.wr(intfReg(i, kIntfDispVEnd), to.intf.dispVEnd);
    io.wr(intfReg(i, kIntfDispHctl), to.intf.dispHctl);
    io.wr(intfReg(i, kIntfDataHctl), to.intf.dataHctl);
    io.wr(intfReg(i, kIntfConfig2), io.rd(intfReg(i, kIntfConfig2)) | kDynamicRefresh);
    io.wr(intfReg(i, kIntfProgFetch), fetch * to.timing.htotal + 1);
    io.wr(intfReg(i, kIntfProgDrStart), fetch);
  }
}

template <class Io>
struct PanelDcsAdapter {
  Io &io;
  uint32_t rd(uint64_t pa) { return io.rd(pa); }
  bool wr(uint64_t pa, uint32_t v)
  {
    io.wr(pa, v);
    return true;
  }
  void delayUs(uint32_t us) { io.delayUs(us); }
  void sleepMs(uint32_t ms) { io.sleepMs(ms); }
  uint64_t nowUs() { return io.nowUs(); }
  uintptr_t irqOff() { return io.irqOff(); }
  void irqRestore(uintptr_t s) { io.irqRestore(s); }
};

template <class Io>
const char *sendRateGroup(Io &io, const Mode &to, bool b2First)
{
  PanelDcsAdapter<Io> adapter{io};
  panel::Options opt{};
  opt.lowPower = true;
  const uint8_t page10[2] = {0xff, 0x10};
  const uint8_t unlock[2] = {0xfb, 0x01};
  const uint8_t regB2[2] = {0xb2, to.b2};
  const uint8_t regB3[2] = {0xb3, to.b3};
  const uint8_t *seq[4] = {page10, unlock, b2First ? regB2 : regB3, b2First ? regB3 : regB2};
  for (const uint8_t *cmd : seq) {
    panel::Packet pk{};
    if (!panel::dcsWrite(cmd, 2, &pk)) return "bad rate DCS packet";
    const panel::Sent sent = panel::sendPacket(adapter, pk, cmd[0], opt, false);
    if (!sent.ok) return sent.why && sent.why[0] ? sent.why : "rate DCS send failed";
  }
  return nullptr;
}

// Null once `to` is scanned out, else why not. Caller holds the flip/CTL lock.
template <class Io>
const char *change(Io &io, unsigned ctl, const Mode &from, const Mode &to, unsigned stillHz, bool b2First)
{
  cold::Image now, next;
  if (!cold::image(from, &now) || !cold::image(to, &next)) return "no link timing for the mode";
  if (waitFlush(io, ctl, ~0u, kLatchUs) < 0) return "an earlier flush is still pending";
  for (unsigned i = 1; i <= 2; ++i) {
    if ((io.rd(intfReg(i, kIntfCountEn)) & kCountersOn) != kCountersOn)
      io.wr(intfReg(i, kIntfCountEn), kCountersOn);
  }
  if (scanoutKbps(to) > scanoutKbps(from) && !io.bandwidth(scanoutKbps(to))) return "no DRAM bandwidth";

  if (to.hasRateRegs && (!from.hasRateRegs || to.b2 != from.b2 || to.b3 != from.b3)) {
    if (const char *err = sendRateGroup(io, to, b2First)) return err;
  }

  // Stage all DSI + INTF timing words inside the first half of an active frame so both latch at the next VSYNC.
  const cold::LinkTiming &t = now.timing;
  const unsigned first = t.vsync + t.vbp, last = first + t.vactive / 2;
  uintptr_t interrupts;
  for (;;) {
    if (!waitLines(io, first, last, t.vtotal, kLatchUs, uint32_t(t.htotal * 1000000000ull / now.rate.pclkHz)))
      return "the panel is not scanned";
    interrupts = io.irqOff();
    const uint32_t line = io.rd(intfReg(1, kIntfLineCount));
    if (line >= first && line <= last) break;
    io.irqRestore(interrupts);
  }
  stage(io, next, to.hz, stillHz);
  io.wr(ctlReg(ctl, kCtlIntfFlush), kIntfFlushDsi);
  io.wr(ctlReg(ctl, kCtlFlush), kFlushIntf);
  io.irqRestore(interrupts);

  // Wait for frame edge plus Qualcomm's dsi_ctrl_timing_db_update() settle.
  Frames edge;
  const bool ended = waitFrameEdge(io, kLatchUs, &edge);
  io.sleepMs(2);
  for (unsigned l = 0; l < 2; ++l) {
    io.wr(dsiReg(l, kDsiTimingFlush), 0);
    io.wr(dsiReg(l, kDsiTimingDb), 0);
  }
  if (!ended) return "no frame followed";
  if (waitFlush(io, ctl, kFlushIntf, kLatchUs) < 0) return "the timing engines did not take the mode";
  if (scanoutKbps(to) < scanoutKbps(from)) io.bandwidth(scanoutKbps(to));
  return nullptr;
}

}  // namespace timing
}  // namespace sm8750dpu
