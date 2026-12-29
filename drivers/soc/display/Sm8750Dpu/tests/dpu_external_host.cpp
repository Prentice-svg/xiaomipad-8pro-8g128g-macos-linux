// SPDX-License-Identifier: BSD-2-Clause-Patent
#define SM8750_DPU_HOST_TEST 1
#include "PianoDpuBoard.h"
#include "DpuFlip.h"
#include <cassert>
#include <cstdio>
#include <map>
#include <vector>

namespace sm8750dpu::smmu {
bool managedPage(uint64_t) { return true; }
}

namespace {
using namespace sm8750dpu;
using namespace sm8750dpu::flip;

struct FakeSurface {
  uint64_t length = 0;
  uint64_t basePa = 0;
  explicit FakeSurface(uint64_t pa, uint64_t len) : length(len), basePa(pa) {}
};

struct FakeHw {
  std::map<uint64_t, uint32_t> regs;
  uint64_t tUs = 1000;
  uint32_t seq = 1;
  uint32_t rd(uint64_t pa) const {
    auto it = regs.find(pa);
    return it == regs.end() ? 0u : it->second;
  }
  void wr(uint64_t pa, uint32_t v) {
    regs[pa] = v;
    if (pa == output::ctl(kCtlFlush) || pa == kMdp + kCtlBase + kCtlFlush) {
      regs[pa] = 0;
      ++seq;
    }
    if (pa == output::intf(kIntfEn) && v == 0) {
      regs[output::intf(kIntfStatus)] = 0;
    }
    if (pa == output::ctl(kCtlSwReset)) {
      regs[pa] = 0;
    }
  }
  void barrier() {}
  uint32_t smmuRd(uint32_t) const { return 0; }
  void smmuWr(uint32_t, uint32_t) {}
  uint64_t nowUs() const { return tUs; }
  void delayUs(uint32_t us) { tUs += us; }
  void sleepMs(uint32_t ms) { tUs += uint64_t(ms) * 1000; }
  template <class Fn> void withIntrLock(Fn &&fn) { fn(); }
  template <class Fn> void withTlbLock(Fn &&fn) { fn(); }
  void vsyncArm() {}
  bool waitVsync(uint32_t) { tUs += 1000; return true; }
  void attachIrq() {}
  bool irqLive() const { return true; }
  void irqMiss() {}
  void irqDelivered() {}
  uint32_t takeIrqBits() { return 0; }
  uint64_t lastVsyncAbs() const { return tUs * 1000; }
  uint64_t lastVsyncSeq() const { return seq; }
  uint64_t surfaceLength(const Sm8750DpuFlipRequest &r) const {
    return static_cast<const FakeSurface *>(r.surface)->length;
  }
  bool surfaceMap(const Sm8750DpuFlipRequest &r, uint64_t *pages, unsigned maxPages, unsigned *count, void **cookie, const char **why) {
    auto *s = static_cast<const FakeSurface *>(r.surface);
    const unsigned n = unsigned((s->length + 4095) / 4096);
    if (n > maxPages) { *why = "too big"; return false; }
    for (unsigned i = 0; i < n; ++i) pages[i] = s->basePa + uint64_t(i) * 4096;
    *count = n;
    *cookie = const_cast<FakeSurface *>(s);
    return true;
  }
  void surfaceRelease(void *) {}
  uint64_t irqCount() const { return seq; }
  void clean(const void *, size_t) {}
  unsigned surfaceCacheMode(void *) const { return 1; }
  CleanPages surfaceAttributes(const uint64_t *, unsigned) const { return {}; }
  bool surfaceCleanPhysical(const uint64_t *, uint64_t, uint64_t) { return true; }
  bool cursorMap(const Sm8750DpuCursorRequest &, uint64_t *, unsigned, unsigned *, void **, const char **) { return false; }
  void cursorRelease(void *) {}
  void note(const char *, ...) {}
  void noteFault(const char *, ...) {}
};
}  // namespace

int main() {
#if SM8750_DPU_EXTERNAL
  FakeHw hw;
  Shared shared{};
  shared.smmuOn = true;
  std::vector<uint64_t> baseTables(smmu::kTablePages * 512, 0);
  std::vector<uint64_t> extTables(smmu::kExternalTablePages * 512, 0);
  shared.tables.cpu = baseTables.data();
  shared.tables.pa = 0x10000000ull;
  smmu::buildTables(shared.tables, [](const void *, size_t) {});
  smmu::addExternal(shared.tables, extTables.data(), 0x20000000ull, [](const void *, size_t) {});
  Flipper<FakeHw, ExternalOutput> ext(hw, shared);
  std::vector<uint64_t> pages(smmu::kExternalSurfaces.slotPages(), 0);
  ext.pages = pages.data();
  const Sm8750DpuTiming t{2560, 48, 32, 80, 1440, 3, 5, 33, 241500, false, false};
  assert(ext.start(t, 2));
  assert(ext.ubwcReady && ext.cursorReady);

  FakeSurface sFull(0x8d0000000ull, 73728ull + 1440ull * 10240ull);
  Sm8750DpuFlipRequest q{};
  q.size = sizeof q;
  q.version = kSm8750DpuFlipVersion;
  q.output = kSm8750DpuExternal;
  q.surface = &sFull;
  q.memory = &sFull.length;
  q.width = 2560;
  q.height = 1440;
  q.rowBytes = 10240;
  q.flagsBytes = 73728;
  q.flagsRowBytes = 192;
  q.format = kFourccBgra;
  q.planes = 1;
  assert(ext.request(q) == kSm8750DpuFlipShown && q.latched == 1);
  const uint64_t dma0 = kMdp + kPipes[output::kPipe[0]].base;
  assert(hw.rd(dma0 + kOpMode) == (cursor::kOpModeValue | ubwc::kOpModeDecompress));

  FakeSurface sMirror(0x8d4000000ull, 73728ull + 1440ull * 8704ull);
  q = {};
  q.size = sizeof q;
  q.version = kSm8750DpuFlipVersion;
  q.output = kSm8750DpuExternal;
  q.surface = &sMirror;
  q.memory = &sMirror.length;
  q.width = 2157;
  q.height = 1440;
  q.sourceWidth = 2157;
  q.sourceHeight = 1440;
  q.rowBytes = 8704;
  q.flagsBytes = 73728;
  q.flagsRowBytes = 192;
  q.format = kFourccBgra;
  q.planes = 1;
  assert(ext.request(q) == kSm8750DpuFlipShown && q.latched == 1);
  assert(hw.rd(dma0 + kSrcSize) == ((1440u << 16) | 2157u));
  assert(hw.rd(dma0 + kOutSize) == ((1440u << 16) | 2157u));
  assert(hw.rd(dma0 + kOutXy) == 201u);
  assert(hw.rd(dma0 + kSrcXy) == 0u);

  q = {};
  q.size = sizeof q;
  q.version = kSm8750DpuFlipVersion;
  q.output = kSm8750DpuExternal;
  assert(ext.request(q) == kSm8750DpuFlipShown && q.latched == 1);
  assert(hw.rd(dma0 + kSrcSize) == ((1440u << 16) | 2560u));
  assert(hw.rd(dma0 + kOutXy) == 0u);
  assert(ext.stop());

  // 4K 120Hz DSC + Widebus + UBWC external output check
  Sm8750DpuDscConfig dsc{};
  dsc.slices = 4;
  dsc.versionMinor = 2;
  dsc.lineBufDepth = 9;
  dsc.blockPred = true;
  dsc.width = 3840;
  dsc.height = 2160;
  dsc.sliceWidth = 960;
  dsc.sliceHeight = 108;
  dsc.initialDecDelay = 706;
  dsc.scaleIncrementInterval = 2623;
  dsc.scaleDecrementInterval = 13;
  dsc.nflBpgOffset = 232;
  dsc.sliceBpgOffset = 152;
  dsc.finalOffset = 4336;
  const Sm8750DpuTiming t4k120{3840, 176, 88, 296, 2160, 8, 10, 72, 1188000, false, false};
  assert(ext.start(t4k120, 2, dsc));
  assert(ext.layout.mixers == 2 && ext.layout.dsc.slices == 4);
  assert((hw.rd(output::intf(kIntfConfig2)) & (output::kConfig2Wide | output::kConfig2Compressed)) ==
         (output::kConfig2Wide | output::kConfig2Compressed));
  assert(hw.rd(output::ctl(kCtlDscActive)) == dsc::kEncoders);
  FakeSurface s4k(0x8e0000000ull, 294912ull + 2160ull * 15360ull);
  q = {};
  q.size = sizeof q;
  q.version = kSm8750DpuFlipVersion;
  q.output = kSm8750DpuExternal;
  q.surface = &s4k;
  q.memory = &s4k.length;
  q.width = 3840;
  q.height = 2160;
  q.rowBytes = 15360;
  q.flagsBytes = 294912;
  q.flagsRowBytes = 256;
  q.format = kFourccBgra;
  q.planes = 1;
  assert(ext.request(q) == kSm8750DpuFlipShown && q.latched == 1);
  assert(ext.stop());
  assert(hw.rd(output::ctl(kCtlDscActive)) == 0u);

  std::printf("Sm8750Dpu external UBWC + subrect + 4K120 DSC host tests: passed\n");
#endif
  return 0;
}
