// SPDX-License-Identifier: BSD-2-Clause-Patent
// AdspIpcc.h: the shared IPCC receive line owned by PianoAdsp (SPI 229 / INTID 261).
// Adapted from UniXNU-xiaomipad8pro package/PianoPower/AdspIpcc.h.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace adspipcc {

constexpr uint32_t kSpi = 229;
constexpr uint32_t kNone = 0xffffffffu;
constexpr uint32_t kClientAop = 0, kClientLpass = 3, kClientCdsp = 6, kSignalGlinkQmp = 0, kSignalSmp2p = 2;
constexpr uint32_t kRecvEnable = 0x14, kRecvDisable = 0x18;
constexpr uint32_t id(uint32_t client, uint32_t signal) { return client << 16 | (signal & 0xffff); }
enum : uint32_t { kEvSmp2p = 1, kEvGlink = 2, kEvAop = 4, kCdspSmp2p = 8, kCdspGlink = 16 };
constexpr uint32_t kAdspEvents = kEvSmp2p | kEvGlink | kEvAop;
constexpr uint32_t kCdspEvents = kCdspSmp2p | kCdspGlink;
constexpr uint32_t kCdspEventShift = 3;
constexpr uint32_t bitsFor(uint32_t recvId)
{
    if (recvId == id(kClientLpass, kSignalSmp2p)) return kEvSmp2p;
    if (recvId == id(kClientLpass, kSignalGlinkQmp)) return kEvGlink;
    if (recvId == id(kClientAop, kSignalGlinkQmp)) return kEvAop;
    if (recvId == id(kClientCdsp, kSignalSmp2p)) return kCdspSmp2p;
    if (recvId == id(kClientCdsp, kSignalGlinkQmp)) return kCdspGlink;
    return 0;
}

constexpr uint32_t kFallbackMs = 1000;
constexpr uint32_t sliceMs(uint32_t ladderMs, bool lineLive) { return lineLive ? kFallbackMs : ladderMs; }
constexpr uint32_t kMissLimit = 3;

using CdspHandler = void (*)(uint32_t bits, bool fromIrq);

struct CdspHook {
    CdspHandler handler;
    uint32_t inFlight;

    void set(CdspHandler callback) { __atomic_store_n(&handler, callback, __ATOMIC_SEQ_CST); }
    bool registered() const { return __atomic_load_n(&handler, __ATOMIC_RELAXED) != nullptr; }
    bool busy() const { return __atomic_load_n(&inFlight, __ATOMIC_SEQ_CST) != 0; }
    void deliver(uint32_t bits, bool fromIrq)
    {
        __atomic_add_fetch(&inFlight, 1, __ATOMIC_SEQ_CST);
        if (const auto callback = __atomic_load_n(&handler, __ATOMIC_SEQ_CST))
            callback(bits, fromIrq);
        __atomic_sub_fetch(&inFlight, 1, __ATOMIC_SEQ_CST);
    }
};

struct Core {
    bool on;
    bool draining;
    volatile uint64_t entries;
    volatile uint64_t taken;
    uint64_t adspTaken, cdspSmp2p, cdspGlink;
    CdspHook cdsp;
};
inline bool lineLive(const Core &c) { return __atomic_load_n(&c.on, __ATOMIC_ACQUIRE); }
inline void setLive(Core &c, bool on) { __atomic_store_n(&c.on, on, __ATOMIC_RELEASE); }
inline uint64_t entries(const Core &c) { return __atomic_load_n(&c.entries, __ATOMIC_RELAXED); }
inline uint64_t taken(const Core &c) { return __atomic_load_n(&c.taken, __ATOMIC_ACQUIRE); }
inline uint64_t adspTaken(const Core &c) { return __atomic_load_n(&c.adspTaken, __ATOMIC_ACQUIRE); }

struct CdspStats {
    uint64_t entries, taken, smp2p, glink;
};
inline CdspStats cdspStats(const Core &c)
{
    return {entries(c), taken(c), __atomic_load_n(&c.cdspSmp2p, __ATOMIC_RELAXED),
            __atomic_load_n(&c.cdspGlink, __ATOMIC_RELAXED)};
}

enum class Verdict : uint8_t { none, miss, delivered };
inline Verdict verdict(bool armed, bool timedOut, bool handled, bool polled)
{
    if (!armed) return Verdict::none;
    if (timedOut && !handled && polled) return Verdict::miss;
    return handled || polled ? Verdict::delivered : Verdict::none;
}

struct Drain {
    uint32_t bits, cleared, lpassGlink;
};

template <class Port> bool drain(Port &port, Core &core, bool fromIrq, Drain &result)
{
    if (__atomic_exchange_n(&core.draining, true, __ATOMIC_ACQUIRE)) return false;
    for (; result.cleared < 32; ++result.cleared) {
        const uint32_t bell = port.recvId();
        if (bell == kNone) break;
        port.clear(bell);
        const uint32_t bits = bitsFor(bell);
        result.bits |= bits;
        if (bits == kEvGlink) ++result.lpassGlink;
        if (fromIrq && bits == kCdspSmp2p) __atomic_add_fetch(&core.cdspSmp2p, 1, __ATOMIC_RELAXED);
        if (fromIrq && bits == kCdspGlink) __atomic_add_fetch(&core.cdspGlink, 1, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&core.draining, false, __ATOMIC_RELEASE);
    return true;
}

inline void wakeCdsp(Core &core, uint32_t bits, bool fromIrq)
{
    if (bits & kCdspEvents) core.cdsp.deliver((bits & kCdspEvents) >> kCdspEventShift, fromIrq);
}

template <class Port> uint32_t service(Port &port, Core &core)
{
    __atomic_add_fetch(&core.entries, 1, __ATOMIC_RELAXED);
    Drain result{};
    if (lineLive(core) && !drain(port, core, true, result)) return 0;
    if (!result.cleared) {
        port.stray();
        return 0;
    }
    __atomic_add_fetch(&core.taken, 1, __ATOMIC_RELEASE);
    const uint32_t adsp = result.bits & kAdspEvents;
    if (adsp) {
        __atomic_add_fetch(&core.adspTaken, 1, __ATOMIC_RELEASE);
        port.wake(adsp);
    }
    wakeCdsp(core, result.bits, true);
    return adsp;
}

}  // namespace adspipcc

extern "C" {
void piano_adsp_ipcc_set_cdsp_handler(adspipcc::CdspHandler handler);
bool piano_adsp_ipcc_cdsp_irq_live();
void piano_adsp_ipcc_cdsp_stats(adspipcc::CdspStats *out);
}
