// SPDX-License-Identifier: GPL-2.0-or-later
// Piano (Xiaomi Pad 8 Pro, SM8750) FourSemi FS19xx quad amplifier and TDM pin backend
// for PianoAudio, reusing the hardware-verified Fs19xx, AudioAmps and AudioSafety cores.
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>
#include "Hardware.h"
#include "PianoAudioBoard.h"
#include "Fs19xxPresetData.h"
#include "PianoPins.h"
#include "BitI2c.h"
#include "AudioAmps.h"
#include "AudioSafety.h"
#include "AudioSha256.h"
#include "AudioTuning.h"
#include "AudioSequence.h"
#include "EspFirmware.h"
#include <IOKit/IOService.h>
#include <libkern/c++/OSNumber.h>
#if !PIANO_FS19XX_EMBEDDED_PRESET
#include "EspPins.h"
#endif

namespace piano {
namespace {

struct Pin {
    Mmio reg;
    uint32_t ctl;
    uint32_t io;
};

constexpr unsigned kI2cHalfUs = 3;
constexpr unsigned kI2cStretchUs = 2000;
constexpr unsigned kAmpCount = AUDIO_AMPS;

Pin gSda, gScl;
Pin gReset[kAmpCount];
Pin gTdm[4];
sm8750audio::BitI2c gI2c;
bool gBusMapped;
bool gBusMuxed;
AudioAmps gAmps;
bool gAmpsInitialized;
AudioChain gSafetyChain;
bool gSafetyReady;

#if !PIANO_FS19XX_EMBEDDED_PRESET
espfw::Image gEspPreset;
#endif

uint8_t *gTuningBlob;
uint32_t gTuningBlobBytes;
AudioTuningPack gTuningPack;
bool gTuningValid;
uint8_t *gDapMutable;
uint32_t gDapMutableBytes;

void oobCleanCb(void *addr, uint32_t bytes) { dmaClean(addr, bytes); }
void oobInvalidateCb(void *addr, uint32_t bytes) { dmaInvalidate(addr, bytes); }

void delayUs(void *, unsigned us) {
    uint64_t interval = 0;
    nanoseconds_to_absolutetime(uint64_t(us) * 1000u, &interval);
    const uint64_t start = mach_absolute_time();
    while (mach_absolute_time() - start < interval) {
        asm volatile("yield");
    }
}

void sleepUs(void *, uint32_t us) {
    if (us >= 1000u) IOSleep(us / 1000u);
    if (us % 1000u) IODelay(us % 1000u);
}

bool mapPin(Pin &pin, unsigned number, bool refuseForeign) {
    if (pin.reg.map) return true;
    if (!pin.reg.open(PIANO_AUDIO_TLMM + uint64_t(number) * 0x1000u, 0x1000u)) {
        IOLog("PianoAudio: gpio%u map failed\n", number);
        return false;
    }
    pin.ctl = pin.reg.read(0);
    pin.io = pin.reg.read(4);
    if (refuseForeign && pianoaudio::foreign(pin.ctl)) {
        IOLog("PianoAudio: gpio%u is routed to island TLMM (ctl %#x), refusing\n", number, pin.ctl);
        pin.reg.close();
        return false;
    }
    return true;
}

void restorePin(Pin &pin) {
    if (!pin.reg.map) return;
    pin.reg.write(4, pin.io & 2u);
    pin.reg.write(0, pin.ctl);
    pin.reg.close();
}

void setLine(Pin &pin, bool release) {
    pin.reg.write(0, pianoaudio::i2cCtl(pin.ctl, !release));
}

void ensureBusMuxed() {
    if (gBusMuxed) return;
    gSda.reg.write(4, 0);
    gScl.reg.write(4, 0);
    setLine(gSda, true);
    setLine(gScl, true);
    gBusMuxed = true;
    delayUs(nullptr, 4u * kI2cHalfUs);
}

void restoreBus() {
    if (!gBusMuxed) return;
    gSda.reg.write(4, gSda.io & 2u);
    gSda.reg.write(0, gSda.ctl);
    gScl.reg.write(4, gScl.io & 2u);
    gScl.reg.write(0, gScl.ctl);
    gBusMuxed = false;
}

int busTransfer(void *, uint8_t address, const uint8_t *out, uint32_t outLen, uint8_t *in, uint32_t inLen) {
    if (!gBusMapped) return -1;
    ensureBusMuxed();
    const sm8750audio::I2c r = inLen ? gI2c.writeRead(address, out, outLen, in, inLen)
                                     : gI2c.write(address, out, outLen);
    return r == sm8750audio::I2c::ok ? 0 : -1;
}

void busDone(void *) {
    restoreBus();
}

int ampReset(void *, unsigned slot, int release) {
    if (slot >= kAmpCount) return -1;
    const unsigned gpio = piano_amp_reset_gpios[slot];
    if (!mapPin(gReset[slot], gpio, false)) return -1;
    Pin &pin = gReset[slot];
    // Write output level before enabling output to avoid a glitch; claim eGPIO on gpio107/108.
    pin.reg.write(4, pianoaudio::resetIo(release != 0));
    pin.reg.write(0, pianoaudio::resetCtl(pin.ctl));
    return 0;
}

const Fs19xxBus kFsBus = {nullptr, busTransfer, sleepUs};
const AudioAmpsIo kAmpsIo = {nullptr, &kFsBus, ampReset, busDone};

bool acquirePreset(const uint8_t **data, uint32_t *size) {
#if PIANO_FS19XX_EMBEDDED_PRESET
    *data = piano_fs19xx_preset_bytes;
    *size = piano_fs19xx_preset_size;
    return true;
#else
    if (!gEspPreset.load(presetPin, nullptr, true)) {
        IOLog("PianoAudio: missing or invalid ESP amplifier preset\n");
        return false;
    }
    *data = gEspPreset.data;
    *size = gEspPreset.bytes;
    return true;
#endif
}

bool initBus() {
    if (gBusMapped) return true;
    if (!mapPin(gSda, piano_i2c_pins[0], true) || !mapPin(gScl, piano_i2c_pins[1], true)) {
        restorePin(gSda);
        restorePin(gScl);
        return false;
    }
    gI2c.configure({nullptr,
                    [](void *, bool release) { setLine(gSda, release); },
                    [](void *, bool release) { setLine(gScl, release); },
                    [](void *) { return (gSda.reg.read(4) & 1u) != 0; },
                    [](void *) { return (gScl.reg.read(4) & 1u) != 0; },
                    delayUs},
                   kI2cHalfUs, kI2cStretchUs);
    gBusMapped = true;
    return true;
}

}  // namespace

void releaseAmpPreset() {
#if !PIANO_FS19XX_EMBEDDED_PRESET
    gEspPreset.reset();
#endif
}

bool tdmPins(bool enable) {
    if (!enable) {
        for (auto &pin : gTdm) restorePin(pin);
        return true;
    }
    for (unsigned i = 0; i < 4u; ++i) {
        Pin &pin = gTdm[i];
        if (!mapPin(pin, piano_tdm_pins[i], true)) {
            tdmPins(false);
            return false;
        }
        const uint32_t cfg = pianoaudio::tdmCtl(pin.ctl);
        pin.reg.write(0, cfg);
        if (pin.reg.read(0) != cfg) {
            IOLog("PianoAudio: TDM gpio%u CTL readback mismatch\n", piano_tdm_pins[i]);
            tdmPins(false);
            return false;
        }
    }
    return true;
}

bool ampsProbe() {
    if (!initBus()) return false;
    if (!gAmpsInitialized) {
        audio_amps_init(&gAmps, &kAmpsIo);
        gAmpsInitialized = true;
    }
    const unsigned present = audio_amps_probe(&gAmps);
    const unsigned allMask = (1u << kAmpCount) - 1u;
    if (present != allMask) {
        IOLog("PianoAudio: FS19xx probe mask %#x (expected %#x)\n", present, allMask);
        audio_amps_hold(&gAmps);
        return false;
    }
    const uint8_t *preset = nullptr;
    uint32_t presetBytes = 0;
    if (!acquirePreset(&preset, &presetBytes)) {
        audio_amps_hold(&gAmps);
        return false;
    }
    // acquirePreset verified the compiled owner data or the current ESP digest.
    // audio_amps_configure still checks the FSM CRC, descriptors and each device.
    const int rc = audio_amps_configure(&gAmps, preset, presetBytes, 1);
    if (rc != AudioAmpsOk) {
        IOLog("PianoAudio: FS19xx configure failed: %s (preset: %s, fsm: %s)\n",
              audio_amps_error(rc), audio_preset_error(gAmps.preset), fsm_error(gAmps.preset_fsm));
        return false;
    }
    IOLog("PianoAudio: all four FS19xx identified (0x35/0x37/0x34/0x36), verified preset configured, I2C hub pins restored\n");
    return true;
}

int ampsOnWithProtection(bool protectionVerified) {
    if (!gAmpsInitialized || gAmps.configured != ((1u << kAmpCount) - 1u)) return -1;
    // Fail-closed: unlock FS19XX_GAIN_CAP_PROTECTED (243, -4.5 dB) ONLY when FourSemi TX/RX VI
    // protection, Re25 readback, BSG config and initial battery telemetry were all verified by DSP.
    const bool verified = protectionVerified && gTuningValid;
    const unsigned gainCap = verified ? FS19XX_GAIN_CAP_PROTECTED : FS19XX_GAIN_CAP;
    IOLog("PianoAudio: starting FS19xx amplifiers with gainCap=%u (%s)\n",
          gainCap, verified ? "protected -4.5 dB" : "unprotected -9.0 dB");
    int rc = audio_amps_start_capped(&gAmps, gainCap, gainCap);
    if (rc != AudioAmpsOk) {
        IOLog("PianoAudio: FS19xx start failed: %s\n", audio_amps_error(rc));
        return -1;
    }
    rc = audio_amps_unmute(&gAmps);
    if (rc != AudioAmpsOk) {
        IOLog("PianoAudio: FS19xx unmute failed: %s\n", audio_amps_error(rc));
        return -1;
    }
    const unsigned readBad = audio_amps_read(&gAmps);
    const unsigned checkBad = readBad ? readBad : audio_amps_check(&gAmps);
    if (checkBad) {
        IOLog("PianoAudio: FS19xx status check failed (mask %#x), shutting down amplifiers\n", checkBad);
        audio_amps_off(&gAmps);
        return -1;
    }
    return 0;
}

int ampsOn(void *) {
    return ampsOnWithProtection(false);
}

bool readBatteryForAudio(uint32_t *voltageUv, int32_t *tempDeciC) {
    if (!voltageUv) return false;
    *voltageUv = 0;
    if (tempDeciC) *tempDeciC = 0;
    OSDictionary *matching = IOService::serviceMatching("PianoPower");
    IOService *pwr = matching ? IOService::copyMatchingService(matching) : nullptr;
    OSSafeReleaseNULL(matching);
    if (!pwr) return false;
    OSNumber *vNum = OSDynamicCast(OSNumber, pwr->getProperty("PackVoltageUV"));
    OSNumber *tNum = OSDynamicCast(OSNumber, pwr->getProperty("PackTemperatureCentiC"));
    const uint64_t uv = vNum ? vNum->unsigned64BitValue() : 0;
    const bool haveT = tNum != nullptr;
    const int64_t centiC = haveT ? int64_t(tNum->unsigned64BitValue()) : 0;
    pwr->release();
    if (uv < 2500000u || uv > 10000000u) return false;
    *voltageUv = uint32_t(uv);
    if (tempDeciC && haveT) *tempDeciC = int32_t(centiC / 10);
    return haveT;
}

bool loadAudioTuning() {
    if (gTuningValid) return true;
    auto *vol = IOMallocType(espfw::Volume);
    if (!vol) return false;
    bool loaded = false;
    if (vol->mount(true, nullptr)) {
        static const char *const kPaths[] = {
            "EFI/DARWIN/firmware/current/piano-audio-tuning.bin",
            "EFI/DARWIN/piano-audio-tuning.bin",
            "EFI/UniXNU/piano-audio-tuning.bin",
        };
        for (const char *path : kPaths) {
            FatFile file;
            const int rc = fat_open(&vol->fat, path, &file);
            if (rc == FatNotFound) continue;
            if (rc || file.directory || !file.size || file.size > AUDIO_TUNING_MAX_BYTES) {
                IOLog("PianoAudio: invalid tuning file %s (rc=%d size=%u)\n", path, rc, file.size);
                break;
            }
            auto *buf = static_cast<uint8_t *>(IOMallocData(file.size));
            if (!buf) break;
            if (!fat_read(&vol->fat, &file, 0, buf, file.size)) {
                AudioTuningPack parsed;
                const int prc = audio_tuning_parse(buf, file.size, &parsed);
                if (prc == AUDIO_TUNING_OK) {
                    gTuningBlob = buf;
                    gTuningBlobBytes = file.size;
                    gTuningPack = parsed;
                    gTuningValid = true;
                    uint32_t dapSize = 0;
                    const uint8_t *dapSrc = audio_tuning_section(&gTuningPack, PAT_SEC_DOLBY_DAP, &dapSize);
                    if (dapSrc && dapSize) {
                        gDapMutable = static_cast<uint8_t *>(IOMallocData(dapSize));
                        if (gDapMutable) {
                            memcpy(gDapMutable, dapSrc, dapSize);
                            gDapMutableBytes = dapSize;
                        }
                    }
                    IOLog("PianoAudio: loaded %s (%u B, sections=%u, prot=%d, dap=%d, micDsp=%d)\n",
                          path, file.size, gTuningPack.section_count,
                          audio_tuning_has_speaker_prot(&gTuningPack),
                          gDapMutable != nullptr,
                          audio_tuning_has_mic_dsp(&gTuningPack));
                    loaded = true;
                } else {
                    IOLog("PianoAudio: rejected tuning pack %s (err=%d)\n", path, prc);
                    IOFreeData(buf, file.size);
                }
            } else {
                IOFreeData(buf, file.size);
            }
            break;
        }
    }
    IOFreeType(vol, espfw::Volume);
    return loaded;
}

void releaseAudioTuning() {
    if (gDapMutable) { IOFreeData(gDapMutable, gDapMutableBytes); gDapMutable = nullptr; gDapMutableBytes = 0; }
    if (gTuningBlob) { IOFreeData(gTuningBlob, gTuningBlobBytes); gTuningBlob = nullptr; gTuningBlobBytes = 0; }
    gTuningPack = {};
    gTuningValid = false;
}

bool audioTuningHasSpeakerProt() { return gTuningValid && audio_tuning_has_speaker_prot(&gTuningPack) != 0; }
bool audioTuningHasDap() { return gTuningValid && gDapMutable != nullptr && gDapMutableBytes != 0; }
bool audioTuningHasMicDsp() { return gTuningValid && audio_tuning_has_mic_dsp(&gTuningPack) != 0; }

void applySpeakerTuning(ArPlaybackPlan &plan, int32_t dapLevelQ4) {
    if (!gTuningValid) return;
    plan.oob_phys = pcmIova + oobSpeakerOffset;
    plan.oob_bytes = oobBytes;
    plan.oob_virt = pcmAt(oobSpeakerOffset);
    plan.oob_clean = oobCleanCb;
    plan.oob_invalidate = oobInvalidateCb;
    if (audio_tuning_has_speaker_prot(&gTuningPack)) {
        plan.tdm_rx_extra = audio_tuning_section(&gTuningPack, PAT_SEC_TDM_RX, &plan.tdm_rx_extra_bytes);
        plan.tdm_tx_extra = audio_tuning_section(&gTuningPack, PAT_SEC_TDM_TX, &plan.tdm_tx_extra_bytes);
        plan.fsm_rx_cfg = audio_tuning_section(&gTuningPack, PAT_SEC_FSM_RX, &plan.fsm_rx_cfg_bytes);
        plan.fsm_tx_cfg = audio_tuning_section(&gTuningPack, PAT_SEC_FSM_TX, &plan.fsm_tx_cfg_bytes);
        for (unsigned i = 0; i < 4u; ++i) plan.re25[i] = gTuningPack.re25[i];
        uint32_t uv = 0;
        int32_t tempDeciC = 0;
        plan.battery_has_temp = readBatteryForAudio(&uv, &tempDeciC) ? 1 : 0;
        plan.battery_uv = uv;
        plan.battery_temp_deci_c = tempDeciC;
    }
    if (gDapMutable && gDapMutableBytes) {
        const uint32_t enable = dapLevelQ4 > AR_DAP_BYPASS_LEVEL ? 1u : 0u;
        if (audio_tuning_patch_dap_level(gDapMutable, gDapMutableBytes, AR_IID_PLAY_DAP, dapLevelQ4, enable) == AUDIO_TUNING_OK) {
            plan.dap_cfg = gDapMutable;
            plan.dap_cfg_bytes = gDapMutableBytes;
            plan.dap_level_q4 = dapLevelQ4;
            plan.dap_enable = enable;
        }
    }
}

void applyMicTuning(ArMicPlan &plan) {
    if (!audioTuningHasMicDsp()) return;
    plan.device.bits = 24;
    plan.oob_phys = pcmIova + oobMicOffset;
    plan.oob_bytes = oobBytes;
    plan.oob_virt = pcmAt(oobMicOffset);
    plan.oob_clean = oobCleanCb;
    plan.oob_invalidate = oobInvalidateCb;
    plan.adc_cfg = audio_tuning_section(&gTuningPack, PAT_SEC_MIC_ADC, &plan.adc_cfg_bytes);
    plan.iir_cfg = audio_tuning_section(&gTuningPack, PAT_SEC_MIC_IIR, &plan.iir_cfg_bytes);
    plan.drc_cfg = audio_tuning_section(&gTuningPack, PAT_SEC_MIC_DRC, &plan.drc_cfg_bytes);
    plan.ns_cfg = audio_tuning_section(&gTuningPack, PAT_SEC_MIC_NS, &plan.ns_cfg_bytes);
}

int ampsOff(void *) {
    if (!gAmpsInitialized) return 0;
    const unsigned bad = audio_amps_off(&gAmps);
    if (bad) {
        IOLog("PianoAudio: FS19xx shutdown bus error mask %#x (held in reset)\n", bad);
        return -1;
    }
    return 0;
}

void playbackFilterReset() {
    audio_chain_init(&gSafetyChain, 4u);
    audio_chain_set_ceiling(&gSafetyChain, AUDIO_CEILING_MAX);
    audio_chain_set_gain(&gSafetyChain, AUDIO_Q15_ONE);
    gSafetyReady = true;
}

void playbackFilter(int16_t *quadFrames, unsigned frames) {
    if (!gSafetyReady) playbackFilterReset();
    audio_chain_run(&gSafetyChain, quadFrames, frames);
}

}  // namespace piano
