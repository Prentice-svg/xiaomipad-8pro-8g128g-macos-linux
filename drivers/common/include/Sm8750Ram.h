// SPDX-License-Identifier: BSD-2-Clause-Patent
// Physical-address domain helpers adapted to the xiaomipad-8pro-macos-linux kernel KPI
// (uses gPhysBase/gPhysSize directly, without requiring k27 0136 piano_ram_page_managed).
#ifndef SM8750_RAM_H
#define SM8750_RAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace pianoram {

constexpr uint64_t kPage = 4096ull;
using Managed = bool (*)(uint64_t page);

inline bool pageAligned(uint64_t pa) { return (pa & (kPage - 1)) == 0; }
inline bool rangeOk(uint64_t pa, uint64_t bytes)
{
  return bytes && pageAligned(pa) && pageAligned(bytes) && bytes <= UINT64_MAX - pa;
}

inline bool rangeUnmanaged(uint64_t pa, uint64_t bytes, Managed managed)
{
  if (!rangeOk(pa, bytes) || !managed) return false;
  for (uint64_t off = 0; off < bytes; off += kPage)
    if (managed((pa + off) >> 12)) return false;
  return true;
}

struct FirmwareRange {
  uint64_t base, end;
  uint8_t kind;
  const char *name;
};
enum FirmwareKind : uint8_t { FwLoader = 1, FwDsp = 2, FwPersist = 3, FwSplash = 4, FwOther = 5 };

// Region0 board firmware carve-outs needed by CDSP/FastRPC validation (SM8750 piano).
inline constexpr FirmwareRange kFirmwareRanges[] = {
    {0x82600000ull, 0x82700000ull, FwOther, "global-sync"},
    {0x9d200000ull, 0x9eb00000ull, FwDsp, "cdsp (reserved for its PAS loader at remoteproc@32300000)"},
    {0x9eb00000ull, 0x9eb80000ull, FwOther, "q6-cdsp-dtb"},
};

inline const FirmwareRange *firmwareRange(uint64_t pa)
{
  for (const auto &r : kFirmwareRanges)
    if (pa >= r.base && pa < r.end) return &r;
  return nullptr;
}

inline bool firmwareReserved(uint64_t pa, uint64_t bytes, Managed managed,
                             const char **which = nullptr, const char **why = nullptr)
{
  const FirmwareRange *r = nullptr;
  const char *w = nullptr;
  if (!rangeOk(pa, bytes)) w = "not whole 4 KiB pages";
  else if (!rangeUnmanaged(pa, bytes, managed)) w = "XNU manages a page of it";
  else {
    r = firmwareRange(pa);
    if (!r || bytes > r->end - pa) w = "not contained in a board firmware reservation";
  }
  if (why) *why = w;
  if (which) *which = w ? nullptr : r->name;
  return !w;
}

struct PaGate {
  uint64_t top;
  static constexpr uint64_t reachOf(unsigned bits)
  {
    return bits >= 64 ? UINT64_MAX : (uint64_t(1) << bits) - 1;
  }
  bool allows(unsigned bits) const { return top && top - 1 <= reachOf(bits); }
};

#ifdef KERNEL
extern "C" {
extern uint64_t gPhysBase;
extern uint64_t gPhysSize;
}

inline bool managedPageNumber(uint64_t page)
{
  if (!gPhysSize || page > (UINT64_MAX >> 12)) return false;
  const uint64_t pa = page << 12;
  return pa >= gPhysBase && (pa - gPhysBase) < gPhysSize;
}

inline bool pageManaged(uint64_t pa) { return pageAligned(pa) && managedPageNumber(pa >> 12); }
inline bool linearMapped(uint64_t pa) { return pageManaged(pa); }
inline PaGate gate()
{
  if (!gPhysSize || gPhysSize > UINT64_MAX - gPhysBase) return PaGate{0};
  return PaGate{gPhysBase + gPhysSize};
}
#endif

} // namespace pianoram

#endif /* SM8750_RAM_H */
