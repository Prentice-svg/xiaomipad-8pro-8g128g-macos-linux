// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware Adaptive Variable Refresh (AVR) for lit video-mode panels on SM8750:
// stretches vertical front porch while the screen is idle, without interrupting the frame in flight.
#pragma once
#include "DpuColdLink.h"
#include "DpuOutput.h"
#include "DpuSlices.h"

namespace sm8750dpu {
namespace timing {

using namespace slices;

constexpr uint32_t kLatchUs = 84000;   // msm dpu_encoder_phys.h KICKOFF_TIMEOUT_MS

// sde_hw_intf_avr_setup extends the frame by whole lines before converting to pixel clocks.
constexpr uint32_t stillPeriod(const cold::LinkTiming &t, unsigned hz, unsigned stillHz)
{
  return uint32_t(uint64_t(t.vtotal) * hz / stillHz * t.htotal);
}

// Configure (or disable when stillHz == 0 or stillHz >= mode.hz) the timing engines' adaptive refresh
// (Qualcomm sde_hw_intf_avr_setup(), continuous mode). Returns true when AVR is active and latched.
template <class Io>
bool prepareStill(Io &io, unsigned ctl, const Mode &mode, unsigned stillHz)
{
  cold::Image now;
  if (!cold::image(mode, &now) || waitFlush(io, ctl, ~0u, kLatchUs) < 0) return false;
  if (!stillHz || stillHz >= mode.hz) {
    for (unsigned i = 1; i <= 2; ++i) io.wr(intfReg(i, kIntfAvrControl), 0);
    for (unsigned l = 0; l < 2; ++l) io.wr(dsiReg(l, kDsiVidCfg0), io.rd(dsiReg(l, kDsiVidCfg0)) & ~kDsiVidAvr);
    io.wr(ctlReg(ctl, kCtlIntfFlush), kIntfFlushDsi);
    io.wr(ctlReg(ctl, kCtlFlush), kFlushIntf);
    waitFlush(io, ctl, kFlushIntf, kLatchUs);
    return false;
  }
  for (unsigned l = 0; l < 2; ++l) io.wr(dsiReg(l, kDsiVidCfg0), io.rd(dsiReg(l, kDsiVidCfg0)) | kDsiVidAvr);
  for (unsigned i = 1; i <= 2; ++i) {
    io.wr(intfReg(i, kIntfAvrMode), 0);
    io.wr(intfReg(i, kIntfAvrVtotal), stillPeriod(now.timing, mode.hz, stillHz));
  }
  io.wr(ctlReg(ctl, kCtlIntfFlush), kIntfFlushDsi);
  io.wr(ctlReg(ctl, kCtlFlush), kFlushIntf);
  return waitFlush(io, ctl, kFlushIntf, kLatchUs) >= 0;
}

}  // namespace timing
}  // namespace sm8750dpu
