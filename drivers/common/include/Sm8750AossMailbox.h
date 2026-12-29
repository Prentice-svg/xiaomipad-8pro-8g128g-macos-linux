// SPDX-License-Identifier: GPL-2.0-or-later
// Shared AOSS QMP mailbox ownership guard across GPU, ADSP, and CDSP.
// Uses sm8750_aoss_qmp_owner (defined strongly in Sm8750Gpu.cpp, imported weakly by Adreno830Start.cpp).
#pragma once
#include <IOKit/IOLib.h>
#include <stdint.h>

extern "C" volatile uint32_t sm8750_aoss_qmp_owner;

class PianoAossMailboxGuard {
public:
    PianoAossMailboxGuard() = default;
    PianoAossMailboxGuard(const PianoAossMailboxGuard &) = delete;
    PianoAossMailboxGuard &operator=(const PianoAossMailboxGuard &) = delete;

    bool take(uint32_t owner = 0x43445350u /* 'CDSP' */)
    {
        for (unsigned i = 0; i < 500; ++i) {
            uint32_t free = 0;
            if (__atomic_compare_exchange_n(&sm8750_aoss_qmp_owner, &free, owner, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                held = true;
                return true;
            }
            IOSleep(10);
        }
        return false;
    }

    ~PianoAossMailboxGuard()
    {
        if (held) __atomic_store_n(&sm8750_aoss_qmp_owner, 0u, __ATOMIC_RELEASE);
    }

private:
    bool held = false;
};
