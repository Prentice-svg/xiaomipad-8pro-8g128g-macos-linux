// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>

#include "AudioSequence.h"

namespace piano {
struct Mmio {
    IOMemoryMap *map;
    uintptr_t base;
    bool open(uint64_t physical, unsigned size) {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, size);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        base = map ? map->getVirtualAddress() : 0;
        return base != 0;
    }
    void close() { if (map) map->release(); map = nullptr; base = 0; }
    uint32_t read(unsigned offset) const {
        uint32_t value;
        asm volatile("ldr %w0, [%1]" : "=r"(value) : "r"(base + offset) : "memory");
        return value;
    }
    void write(unsigned offset, uint32_t value) const {
        asm volatile("str %w0, [%1]\n dsb sy" :: "r"(value), "r"(base + offset) : "memory");
    }
};
inline uint64_t nowNs() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}
inline uint64_t nowMs() {
    return nowNs() / 1000000;
}
constexpr unsigned pcmDirectionBytes = 64 * 1024, pcmIova = 0x40000000;
constexpr unsigned oobBytes = 32 * 1024;
constexpr unsigned oobSpeakerOffset = 3 * pcmDirectionBytes;
constexpr unsigned oobMicOffset = oobSpeakerOffset + oobBytes;
constexpr unsigned pcmBytes = 4 * pcmDirectionBytes;   // speaker, microphones, display, OOB config scratch
// They share one device-lifetime physical allocation and SMMU domain.
bool preparePcmWindow();
bool preparePlaybackHardware();
void releasePlaybackHardware();
void *pcmAt(unsigned offset);
void dmaClean(void *address, unsigned bytes);
void dmaInvalidate(void *address, unsigned bytes);
bool ampsProbe();
void releaseAmpPreset();
int ampsOn(void *);
int ampsOnWithProtection(bool protectionVerified);
int ampsOff(void *);
bool tdmPins(bool enable);
void playbackFilterReset();
void playbackFilter(int16_t *quadFrames, unsigned frames);
// Optional Project-SunUEFI phases 1-3 runtime tuning pack (piano-audio-tuning.bin on ESP).
bool loadAudioTuning();
void releaseAudioTuning();
bool audioTuningHasSpeakerProt();
bool audioTuningHasDap();
bool audioTuningHasMicDsp();
void applySpeakerTuning(ArPlaybackPlan &plan, int32_t dapLevelQ4);
void applyMicTuning(ArMicPlan &plan);
bool readBatteryForAudio(uint32_t *voltageUv, int32_t *tempDeciC);
}
